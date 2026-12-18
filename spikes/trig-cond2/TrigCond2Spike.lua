-- TrigCond2Spike.lua - THROWAWAY spike 2 for Elektron-style trig conditions on the Maschine+ (Maschine 3.7.3).
-- Not product code. Log-only except one controlled experiment. Answers:
--   Q4 API discovery: raw name lists (next/rawget/getmetatable only, nothing called) of the objects and NI.DATA
--      tables that matter for per-event data, logged once.
--   Q5 Per-group playback: for every group, which pattern plays now (Idea Space scene or arranger section),
--      its position, and a pass counter per group.
--   Q6 Flip in a NON-focused group: a note whose probability the user set to exactly 37 (the marker), in a
--      pattern named TCSPIKE*, alternates 37 / 0 on alternate passes of ITS group's pattern, without
--      changing focus. Each attempt is logged with what happened to focus and selection.
-- No UI changes: no page hooks, the Events page stays NI's.
-- Opt-in: does nothing unless /run/media/mmcblk0p1/TrigCond2/ exists.
-- Kill switch: TrigCond2/off present at load -> nothing hooked; appears while running -> markers back to 37, inert.
-- Safety rules carried over from spike 1: every hook body in pcall, first timer error latches the spike off,
-- native calls only through the guarded helpers (which also refuse nil arguments: nil becomes a C++ null pointer),
-- no pairs() over NI tables or objects, no ParameterAccess, no Maschine userdata kept from one tick to the next.

local DIR = "/run/media/mmcblk0p1/TrigCond2/"
local LOG_PATH = DIR .. "log.txt"
local MARK_PATH = DIR .. "markers.txt"
local OFF_PATH = DIR .. "off"
local TAG = "TCSPIKE"
local MARK_PROB = 37          -- the user's marker value; the only notes the spike ever changes
local MAX_MARKERS = 8
local FULL_SCAN_TICKS = 5     -- 50 Hz timer -> full per-group scan every 100 ms

local function tagged(Name)
    return type(Name) == "string" and Name:sub(1, #TAG) == TAG
end

local function fileExists(Path)
    local F = io.open(Path, "r")
    if F then F:close() return true end
    return false
end

if fileExists(OFF_PATH) then
    print("TrigCond2Spike: " .. OFF_PATH .. " exists, spike is inert")
    return true
end

local LogFile = io.open(LOG_PATH, "a")
if not LogFile then
    print("TrigCond2Spike: cannot open " .. LOG_PATH .. " (folder missing?), spike is inert")
    return true
end

------------------------------------------------------------------------------------------------------------------------
-- State and logging
------------------------------------------------------------------------------------------------------------------------

local S = {
    Tick = 0,
    Active = true,
    Started = false,
    Lines = 0,
    Playing = false,
    Groups = {},          -- group index (0-based) -> per-group playback state (plain Lua values only)
    Markers = {},         -- key -> marker
    Pending = {},         -- key -> { Want, Why, NotBefore }
    MarkersDirty = false, MarkersWritten = 0,
    Q6Off = false,        -- latched: no more flips this session (kill path still restores)
    AbortStreak = 0,
    FlipCount = 0,
    LearnKey = nil, LearnSince = 0,
    LastObs = {},
    RateSec = nil, RateTicks = 0, MaxTickCpu = 0, MaxScanCpu = 0,
    Q4Done = false, Q4Next = 1,
    SetterACandidates = {},   -- Q6a names found by Q4; logged only, never called
    Q6OffSuspect = false,     -- latch reason says the setter itself is suspect: no restores either
    SongPosFlag = false, SongPosDead = false,
    LastDefer = nil, LastDeferTick = -1000,
}

local MAX_LINES = 100000

local function log(Msg)
    if not LogFile or S.Lines >= MAX_LINES then return end
    S.Lines = S.Lines + 1
    LogFile:write(string.format("%d %.3f T%d %s\n", os.time(), os.clock(), S.Tick, Msg))
    if S.Lines == MAX_LINES then
        LogFile:write("LOG CAP REACHED\n")
        LogFile:flush()
    end
end

local function flush()
    if LogFile then LogFile:flush() end
end

local function str(V)
    if type(V) == "number" then
        local I = math.tointeger(V)
        if I then return tostring(I) end
    end
    return tostring(V)
end

------------------------------------------------------------------------------------------------------------------------
-- Guarded access helpers
------------------------------------------------------------------------------------------------------------------------

-- Walks a dotted path with rawget only, so no __index metamethod of Maschine's tables runs.
local function resolve(Path)
    local Ok, V = pcall(function()
        local T = _G
        for Part in Path:gmatch("[^%.]+") do
            if type(T) ~= "table" then return nil end
            T = rawget(T, Part)
        end
        return T
    end)
    if Ok then return V end
    return nil
end

local A = {}
local Missing = {}

local function need(Name, Path)
    local V = resolve(Path)
    if type(V) == "function" then
        A[Name] = V
    else
        Missing[#Missing + 1] = Path .. " (" .. type(V) .. ")"
    end
end

-- Returns the index of the first nil among N packed arguments, or nil.
local function nilArg(Args)
    for I = 1, Args.n do
        if Args[I] == nil then return I end
    end
    return nil
end

-- Obj:Name(...) only if Obj is non-nil, every argument is non-nil and the method is a function.
local function m(Obj, Name, ...)
    if Obj == nil then return false, "nil object" end
    local Args = table.pack(...)
    local NilAt = nilArg(Args)
    if NilAt then return false, "nil argument " .. NilAt .. " to " .. Name end
    return pcall(function()
        local F = Obj[Name]
        if type(F) ~= "function" then error("method " .. Name .. " is " .. type(F)) end
        return F(Obj, table.unpack(Args, 1, Args.n))
    end)
end

local function mv(Obj, Name, ...)
    local Ok, V = m(Obj, Name, ...)
    if Ok then return V end
    return nil
end

-- A[Name](...) only if resolved and every argument is non-nil.
local function c(Name, ...)
    local F = A[Name]
    if not F then return false, "missing " .. Name end
    local Args = table.pack(...)
    local NilAt = nilArg(Args)
    if NilAt then return false, "nil argument " .. NilAt .. " to " .. Name end
    return pcall(F, table.unpack(Args, 1, Args.n))
end

local function cv(Name, ...)
    local Ok, V = c(Name, ...)
    if Ok then return V end
    return nil
end

local function paramValue(Obj, Getter)
    local P = Obj and mv(Obj, Getter)
    return P and mv(P, "getValue") or nil
end

local function resolveApi()
    -- All of these appear in NI's 3.7.3 scripts with the same arguments (README lists where).
    need("getFocusSong", "NI.DATA.StateHelper.getFocusSong")
    need("getFocusGroup", "NI.DATA.StateHelper.getFocusGroup")
    need("getFocusGroupIndex", "NI.DATA.StateHelper.getFocusGroupIndex")
    need("getFocusEventPattern", "NI.DATA.StateHelper.getFocusEventPattern")
    need("getFocusSound", "NI.DATA.StateHelper.getFocusSound")
    need("getFocusSoundIndex", "NI.DATA.StateHelper.getFocusSoundIndex")
    need("getFocusSoundSequence", "NI.DATA.StateHelper.getFocusSoundSequence")
    need("getRangeBegin", "NI.DATA.StateHelper.getFocusPatternActiveRangeBegin")
    need("getRangeEnd", "NI.DATA.StateHelper.getFocusPatternActiveRangeEnd")
    need("getFocusScene", "NI.DATA.StateHelper.getFocusScene")
    need("getFocusSection", "NI.DATA.StateHelper.getFocusSection")
    need("numSelectedInPattern", "NI.DATA.EventPatternTools.getNumSelectedNoteEventsInPatternRange")
    need("getSelProb", "NI.DATA.EventPatternTools.getSelectedNoteEventsProbability")
    need("modifySelProb", "NI.DATA.EventPatternTools.modifySelectedNoteEventsProbability")
    need("getNoteEventByNote", "NI.DATA.EventPatternTools.getNoteEventByNote")
    need("firstSelTime", "NI.DATA.SequenceAlgorithms.getFirstSelectedNoteEventInRangeTime")
    need("numSelInRange", "NI.DATA.SequenceAlgorithms.getNumSelectedNoteEventsInRange")
    need("invalidTick", "NI.DATA.SequenceAlgorithms.invalidTick")
    need("getSoundNoteEvents", "NI.DATA.EventPatternAccess.getSoundNoteEvents")
    need("selectEvents", "NI.DATA.SelectionAccess.selectEvents")
    need("deselectAll", "NI.DATA.SelectionAccess.deselectAllEvents")
    need("getPlayPosition", "NI.DATA.TransportAccess.getPlayPosition")
    need("getPlayingSection", "NI.DATA.TransportAccess.getPlayingSection")
    need("isIdeaSpacePlaying", "NI.DATA.SongAlgorithms.isIdeaSpacePlaying")
    need("getPlayingPattern", "NI.DATA.IdeaSpaceAlgorithms.getPlayingPattern")
    need("patternPos", "NI.DATA.IdeaSpaceAlgorithms.patternCurrentPlayPosition")
    need("sceneGetPattern", "NI.DATA.SceneAccess.getPattern")
    need("sectionName", "NI.DATA.SectionAlgorithms.getName")

    A.COND_GREATER = resolve("NI.DATA.EventPatternTools.COND_GREATER")
    A.COND_GREATER_EQUAL = resolve("NI.DATA.EventPatternTools.COND_GREATER_EQUAL")
    if A.COND_GREATER == nil then Missing[#Missing + 1] = "COND_GREATER" end
    if A.COND_GREATER_EQUAL == nil then Missing[#Missing + 1] = "COND_GREATER_EQUAL" end
    A.INVALID_NOTE = rawget(_G, "CONST_INVALID_NOTE")      -- global used by StepHelper
    A.INV = cv("invalidTick")
    log("API resolved; missing: " .. (#Missing == 0 and "none" or table.concat(Missing, ", ")) ..
        " invalidTick=" .. str(A.INV) .. " CONST_INVALID_NOTE=" .. str(A.INVALID_NOTE))
end

------------------------------------------------------------------------------------------------------------------------
-- Q4: raw API discovery. Reads tables with next/rawget/getmetatable only: no metamethod runs, nothing is called.
-- (pairs() and indexing loops over NI tables hung and crashed Maschine once; the 3.7.3 name list was made this way.)
------------------------------------------------------------------------------------------------------------------------

local TYPECHAR = { ["function"] = "f", table = "t", userdata = "u", string = "s", number = "n", boolean = "b" }
local Q4Seen = {}           -- table -> label already dumped (tables as keys: raw hashing, no metamethod)
local Q4Names = {}          -- label -> sorted list of "name/typechar"

local function rawNames(T)
    local Out, N = {}, 0
    local K, V = next(T)
    while K ~= nil and N < 5000 do
        N = N + 1
        local Name = type(K) == "string" and K or ("<" .. type(K) .. ">")
        Out[#Out + 1] = Name .. "/" .. (TYPECHAR[type(V)] or type(V))
        K, V = next(T, K)
    end
    table.sort(Out)
    return Out, N
end

local CANDIDATE_PATTERNS = { "[Pp]robab", "Id$", "ID", "^id", "Id%u", "[Uu]ser", "[Tt]ag", "[Uu]uid", "[Tt]ime",
                             "[Tt]ick", "[Cc]hance", "[Cc]ondition" }

-- Only methods of the note event types count for Q6a (a function in some Access table has unknown arguments).
local EVENT_LABELS = { "NoteEvent", "NI.DATA.NoteEvent", "NI.DATA.Event", "NI.DATA.TimedEvent", "NI.DATA.LengthEvent" }
local function isEventLabel(Label)
    for _, P in ipairs(EVENT_LABELS) do
        if Label == P or Label:sub(1, #P + 1) == P .. "." then return true end
    end
    return false
end

local function q4Candidates(Label, Names)
    local Hits = {}
    for _, NT in ipairs(Names) do
        local Name = NT:match("^(.*)/[^/]*$") or NT
        for _, Pat in ipairs(CANDIDATE_PATTERNS) do
            if Name:find(Pat) then Hits[#Hits + 1] = NT break end
        end
        -- Q6a: a per-event probability setter on an event type. LOG ONLY: never called by this spike (a raw setter
        -- may skip the Access/undo layer while the audio thread reads the data). Calling one needs a later spike,
        -- after a person has read its signature.
        if isEventLabel(Label) and Name:find("^set") and Name:find("[Pp]robab") and NT:sub(-2) == "/f" then
            S.SetterACandidates[#S.SetterACandidates + 1] = Label .. " " .. Name
            log("Q6a per-event setter candidate found (NOT called): " .. Label .. " " .. Name)
        end
    end
    if #Hits > 0 then log("Q4 CANDIDATES " .. Label .. ": " .. table.concat(Hits, " ")) end
end

local function dumpTable(Label, T, Depth)
    if type(T) ~= "table" then
        log("Q4 " .. Label .. " is " .. type(T))
        return
    end
    if Q4Seen[T] then
        log("Q4 " .. Label .. " = same table as " .. Q4Seen[T])
        return
    end
    Q4Seen[T] = Label
    local Names, N = rawNames(T)
    Q4Names[Label] = Names
    log("Q4 " .. Label .. " [" .. N .. "]: " .. table.concat(Names, " "))
    q4Candidates(Label, Names)
    if Depth <= 0 then return end
    local Idx = rawget(T, "__index")
    if type(Idx) == "table" then dumpTable(Label .. ".__index", Idx, Depth - 1) end
    local Mt = getmetatable(T)
    if Mt ~= nil then dumpTable(Label .. ".<mt>", Mt, Depth - 1) end
end

local function dumpObject(Label, O)
    local OkS, S1 = pcall(tostring, O)
    log("Q4 OBJ " .. Label .. " type=" .. type(O) .. " tostring=" .. (OkS and str(S1) or "error"))
    local Mt = getmetatable(O)
    if Mt == nil then log("Q4 OBJ " .. Label .. " has no metatable") return end
    dumpTable(Label .. ".<mt>", Mt, 2)
end

local NS_PATTERNS = { "Event", "Pattern", "Scene", "Section", "Arranger", "Song", "Selection", "Transport", "Probab",
                      "Sequence", "IdeaSpace", "Clip", "Note", "Group", "Sound", "Workspace", "Step" }

local NSQueue = {}   -- { label, table, depth } waiting to be dumped, a few per step

local function dumpNamespaces()
    local NI_ = rawget(_G, "NI")
    if type(NI_) ~= "table" then log("Q4 NI is " .. type(NI_)) return end
    local Top = rawNames(NI_)
    log("Q4 NI top: " .. table.concat(Top, " "))
    local D = rawget(NI_, "DATA")
    if type(D) ~= "table" then log("Q4 NI.DATA is " .. type(D)) return end
    local Names = rawNames(D)
    log("Q4 NI.DATA top [" .. #Names .. "]: " .. table.concat(Names, " "))
    q4Candidates("NI.DATA", Names)
    for _, NT in ipairs(Names) do
        local Name = NT:match("^(.*)/[^/]*$") or NT
        for _, Pat in ipairs(NS_PATTERNS) do
            if Name:find(Pat) then
                local V = rawget(D, Name)
                if type(V) == "table" then NSQueue[#NSQueue + 1] = { "NI.DATA." .. Name, V, 1 } end
                break
            end
        end
    end
    -- class tables of the object types (sol2 usertype tables), whether or not their name matched above
    for _, Name in ipairs({ "NoteEvent", "Event", "TimedEvent", "LengthEvent", "ParameterEvent", "EventPattern",
                            "EventSet", "Sequence", "Sequences", "Group", "Groups", "Sound", "Sounds", "Song",
                            "Scene", "Scenes", "Section", "Sections", "Patterns", "Workspace", "Maschine",
                            "StateCache", "ArrangerState", "ClipEvent" }) do
        local V = rawget(D, Name)
        if type(V) == "table" then NSQueue[#NSQueue + 1] = { "NI.DATA." .. Name, V, 2 } end
    end
    log("Q4 " .. #NSQueue .. " NI.DATA tables queued for dumping")
end

local function firstNoteEvent()
    local Seq = cv("getFocusSoundSequence", App)
    local B, E = cv("getRangeBegin", App), cv("getRangeEnd", App)
    if not Seq or type(B) ~= "number" or type(E) ~= "number" or E < B then return nil end
    -- same argument form as EventsHelper.onSelectionNotesPitchChanged
    return cv("getNoteEventByNote", Seq, B, E, 0, false, A.COND_GREATER_EQUAL)
end

local function firstEventSet()
    local P, Snd = cv("getFocusEventPattern", App), cv("getFocusSound", App)
    local B, E = cv("getRangeBegin", App), cv("getRangeEnd", App)
    if not P or not Snd or type(B) ~= "number" or type(E) ~= "number" or E < B then return nil end
    return cv("getSoundNoteEvents", P, Snd, B, E - B + 1, A.INVALID_NOTE)
end

-- Objects to dump. Each getter uses only calls that NI's scripts make. Tried round-robin until available.
local Q4Items = {
    { "namespaces", nil },
    { "App", function() return App end },
    { "Workspace", function() return mv(App, "getWorkspace") end },
    { "StateCache", function() return mv(App, "getStateCache") end },
    { "TransportInfo", function() return mv(App, "getTransportInfo") end },
    { "Song", function() return cv("getFocusSong", App) end },
    { "ArrangerState", function() local So = cv("getFocusSong", App) return So and mv(So, "getArrangerState") end },
    { "Groups", function() local So = cv("getFocusSong", App) return So and mv(So, "getGroups") end },
    { "Group", function() return cv("getFocusGroup", App) end },
    { "Patterns", function() local G = cv("getFocusGroup", App) return G and mv(G, "getPatterns") end },
    { "Sounds", function() local G = cv("getFocusGroup", App) return G and mv(G, "getSounds") end },
    { "Sound", function() return cv("getFocusSound", App) end },
    { "EventPattern", function() return cv("getFocusEventPattern", App) end },
    { "Sequence", function() return cv("getFocusSoundSequence", App) end },
    { "NoteEvent", firstNoteEvent },
    { "EventSet", firstEventSet },
    { "Scenes", function() local So = cv("getFocusSong", App) return So and mv(So, "getScenes") end },
    { "Scene", function() return cv("getFocusScene", App) end },
    { "ScenePattern", function()   -- the scene's pattern reference for the focused group (PatternHelper form)
        local Sc, G = cv("getFocusScene", App), cv("getFocusGroup", App)
        return Sc and G and cv("sceneGetPattern", Sc, G) end },
    { "PlayingScene", function() local So = cv("getFocusSong", App) return So and mv(So, "getIdeaSpacePlayingScene") end },
    { "Sections", function() local So = cv("getFocusSong", App) return So and mv(So, "getSections") end },
    { "Section", function() return cv("getFocusSection", App) end },
}

-- One item per call, so a tick never does more than one dump.
local function q4Step()
    if S.Q4Done then return end
    if #NSQueue > 0 then
        for _ = 1, 4 do
            local E = table.remove(NSQueue, 1)
            if not E then break end
            local Ok, Err = pcall(dumpTable, E[1], E[2], E[3])
            if not Ok then log("Q4 error dumping " .. E[1] .. ": " .. str(Err)) end
        end
        flush()
        return
    end
    local Remaining = 0
    for Off = 0, #Q4Items - 1 do
        local I = ((S.Q4Next - 1 + Off) % #Q4Items) + 1
        local Item = Q4Items[I]
        if not Item.done then
            Remaining = Remaining + 1
            local Ok, Err = pcall(function()
                if Item[2] == nil then
                    dumpNamespaces()
                    Item.done = true
                else
                    local O = Item[2]()
                    if O ~= nil then dumpObject(Item[1], O) Item.done = true end
                end
            end)
            if not Ok then
                Item.done = true
                log("Q4 error dumping " .. Item[1] .. ": " .. str(Err))
            end
            S.Q4Next = I + 1
            if Item.done then flush() return end
        end
    end
    if Remaining == 0 then
        S.Q4Done = true
        log("Q4 done; per-event setter candidates for Q6a (not called): " ..
            (#S.SetterACandidates == 0 and "none" or table.concat(S.SetterACandidates, ", ")))
        flush()
    end
end

------------------------------------------------------------------------------------------------------------------------
-- Focus and selection (spike 1 helpers, the (t, t) note range and event-set length 1 are proven on the device)
------------------------------------------------------------------------------------------------------------------------

local function focus()
    local F = {}
    F.Song = cv("getFocusSong", App)
    F.Group = cv("getFocusGroup", App)
    F.GroupIndex = cv("getFocusGroupIndex", App)
    F.Pattern = cv("getFocusEventPattern", App)
    F.SoundIndex = cv("getFocusSoundIndex", App)
    F.Seq = cv("getFocusSoundSequence", App)
    F.Begin = cv("getRangeBegin", App)
    F.End = cv("getRangeEnd", App)
    F.PatternName = paramValue(F.Pattern, "getNameParameter")
    F.SceneName = paramValue(cv("getFocusScene", App), "getNameParameter")
    F.Tagged = tagged(F.PatternName)
    return F
end

local function sameFocus(F1, F2)
    return F1.GroupIndex == F2.GroupIndex and F1.PatternName == F2.PatternName and F1.SoundIndex == F2.SoundIndex
           and F1.SceneName == F2.SceneName
end

local function focusString(F)
    return "g" .. str(F.GroupIndex) .. "|" .. str(F.PatternName) .. "|s" .. str(F.SoundIndex) .. "|scene=" .. str(F.SceneName)
end

local function keyOf(G, PatternName, SoundIndex, Tick, Note)
    return "g" .. str(G) .. "|" .. str(PatternName) .. "|s" .. str(SoundIndex) .. "|t" .. str(Tick) .. "|n" .. str(Note)
end

local function isPlaying()
    return paramValue(mv(App, "getWorkspace"), "getPlayingParameter") == true
end

-- Notes at exactly Tick in Seq, selected only (true) or any (false).
local function notesAt(Seq, Tick, SelectedOnly)
    local Out, Guard = {}, 0
    if A.COND_GREATER_EQUAL == nil or A.COND_GREATER == nil then return Out end
    local Note, Cond = 0, A.COND_GREATER_EQUAL
    while Guard < 128 do
        Guard = Guard + 1
        local Ev = cv("getNoteEventByNote", Seq, Tick, Tick, Note, SelectedOnly, Cond)
        if not Ev then break end
        local N = mv(Ev, "getNote")
        if type(N) ~= "number" or N < Note or (Cond == A.COND_GREATER and N == Note) then break end
        Out[#Out + 1] = N
        if N >= 127 then break end
        Note, Cond = N, A.COND_GREATER
    end
    return Out
end

-- Selected note events of the focused sound: list of {t, n}.
local function selectedInFocus(F)
    local Out = {}
    if not F.Seq or type(F.Begin) ~= "number" or type(F.End) ~= "number" then return Out end
    local T = cv("firstSelTime", F.Seq, F.Begin, F.End)
    local Guard = 0
    while type(T) == "number" and T ~= A.INV and T >= F.Begin and T <= F.End and Guard < 256 do
        Guard = Guard + 1
        for _, N in ipairs(notesAt(F.Seq, T, true)) do Out[#Out + 1] = { t = T, n = N } end
        if T >= F.End then break end
        local Next = cv("firstSelTime", F.Seq, T + 1, F.End)
        if Next == T then break end
        T = Next
    end
    return Out
end

-- Selected note events in Pattern over all sounds of Group (nil if unreadable).
local function countSelected(Pattern, Group, Begin, End)
    if not Pattern or not Group or type(Begin) ~= "number" or type(End) ~= "number" or End < Begin then return nil end
    local Sounds = mv(Group, "getSounds")
    local N = Sounds and mv(Sounds, "size")
    if type(N) ~= "number" then return nil end
    local Total = 0
    for I = 0, N - 1 do
        local Snd = mv(Sounds, "at", I)
        local Seq = Snd and mv(Pattern, "getSoundSequence", Snd)
        if Seq then
            local K = cv("numSelInRange", Seq, Begin, End)
            if type(K) ~= "number" then return nil end
            Total = Total + K
        end
    end
    return Total
end

------------------------------------------------------------------------------------------------------------------------
-- Markers (Q6): learned only from the user's own single selection reading exactly 37, never from a flipped note
------------------------------------------------------------------------------------------------------------------------

local function markerKey(M) return keyOf(M.g, M.pat, M.s, M.t, M.n) end

local function countMarkers()
    local N = 0
    for _ in pairs(S.Markers) do N = N + 1 end   -- our own Lua table, not an NI one
    return N
end

local function writeMarkers()
    local F = io.open(MARK_PATH, "w")
    if not F then log("MARKERS cannot write") return end
    for _, M in pairs(S.Markers) do
        F:write(table.concat({ str(M.g), str(M.s), str(M.t), str(M.n),
                               M.applied == nil and "?" or str(M.applied), M.unverified and "u" or "v", M.pat }, "\t"), "\n")
    end
    F:close()
    S.MarkersDirty = false
    S.MarkersWritten = S.Tick
end

local function queueWant(M, Want, Why)
    if M.applied == Want and not M.unverified then
        S.Pending[markerKey(M)] = nil
        return
    end
    S.Pending[markerKey(M)] = { Want = Want, Why = Why, NotBefore = 0 }
end

local function loadMarkers()
    local F = io.open(MARK_PATH, "r")
    if not F then log("MARKERS none yet") return end
    local Count = 0
    for Line in F:lines() do
        local G, Sd, T, N, Ap, U, Name = Line:match("^(%d+)\t(%d+)\t(%-?%d+)\t(%d+)\t([%d%?]+)\t([uv])\t(.*)$")
        local Gi, Si, Ti, Ni, Ai = tonumber(G), tonumber(Sd), tonumber(T), tonumber(N), tonumber(Ap)
        local InRange = Gi and Si and Ti and Ni and Gi >= 0 and Gi < 64 and Si >= 0 and Si < 64 and Ti >= 0
                        and Ni >= 0 and Ni <= 127 and (Ai == nil or (Ai >= 0 and Ai <= 100))
        if G and not InRange then
            log("MARKERS dropped out-of-range line: " .. Line)
        elseif G and tagged(Name) and Count < MAX_MARKERS then
            local M = { g = Gi, s = Si, t = Ti, n = Ni, pat = Name, applied = Ai, unverified = (U == "u"), loaded = true }
            S.Markers[markerKey(M)] = M
            Count = Count + 1
            if M.applied ~= MARK_PROB or M.unverified then
                queueWant(M, MARK_PROB, "load")
                log("MARKERS " .. markerKey(M) .. " was left at " .. str(Ap) .. " (" .. U .. "): restore to 37 queued")
            end
        end
    end
    F:close()
    log("MARKERS loaded " .. Count)
end

local function learnTick()
    local F = focus()
    if not F.Tagged or F.GroupIndex == nil or F.SoundIndex == nil then S.LearnKey = nil return end
    local NSel = cv("numSelectedInPattern", App)
    if NSel ~= 1 then S.LearnKey = nil return end
    local Sel = selectedInFocus(F)
    if #Sel ~= 1 then S.LearnKey = nil return end
    local P = cv("getSelProb", F.Song, F.Group, false)
    local K = keyOf(F.GroupIndex, F.PatternName, F.SoundIndex, Sel[1].t, Sel[1].n)
    local M = S.Markers[K]
    if M then
        -- read-only observation of a known marker that the user selected: data for checking unverified flips
        if P ~= S.LastObs[K] then
            S.LastObs[K] = P
            log("MARK observed " .. K .. " value=" .. str(P) .. " believed=" .. str(M.applied) ..
                (M.unverified and " (unverified)" or ""))
        end
        if P == MARK_PROB and M.loaded then
            M.loaded = nil
            log("MARK re-learned " .. K .. " (loaded from markers.txt, now seen at 37): flips allowed")
        end
        if type(P) == "number" and P > 0 and P ~= MARK_PROB then
            S.Markers[K] = nil
            S.Pending[K] = nil
            S.MarkersDirty = true
            log("MARK forgotten " .. K .. ": the user set it to " .. str(P) .. "; the spike will not touch it again")
        end
        return
    end
    if P ~= MARK_PROB then S.LearnKey = nil return end
    if S.LearnKey ~= K then
        S.LearnKey, S.LearnSince = K, S.Tick
        return
    end
    -- stable at exactly 37 for one second with the same single selection (not a knob passing through 37)
    if S.Tick - S.LearnSince >= 50 then
        if countMarkers() >= MAX_MARKERS then log("MARK not learned (max " .. MAX_MARKERS .. "): " .. K) S.LearnKey = nil return end
        S.Markers[K] = { g = F.GroupIndex, pat = F.PatternName, s = F.SoundIndex, t = Sel[1].t, n = Sel[1].n,
                         applied = MARK_PROB, unverified = false }
        S.LastObs[K] = P
        S.MarkersDirty = true
        S.LearnKey = nil
        log("MARK learned " .. K)
    end
end

------------------------------------------------------------------------------------------------------------------------
-- Q6: flip one marker without changing focus
------------------------------------------------------------------------------------------------------------------------

-- Finds the marker's pattern and event this tick (fresh objects, never cached). Candidates, all used by NI:
-- the group's playing pattern (Idea Space or the playing section's scene), then the group's focused pattern.
local function resolveTarget(M)
    local T = {}
    T.Song = cv("getFocusSong", App)
    if not T.Song then return nil, "no song" end
    local Groups = mv(T.Song, "getGroups")
    local NG = Groups and mv(Groups, "size")
    if type(NG) ~= "number" or M.g >= NG then return nil, "group " .. str(M.g) .. " gone" end
    T.Group = mv(Groups, "at", M.g)
    if not T.Group then return nil, "no group" end
    local Cands = {}
    if cv("isIdeaSpacePlaying", T.Song) == true then
        Cands[#Cands + 1] = { "playing", cv("getPlayingPattern", T.Song, T.Group) }
    else
        local Sec = cv("getPlayingSection", App)
        local Sc = Sec and mv(Sec, "getScene")
        Cands[#Cands + 1] = { "section", Sc and cv("sceneGetPattern", Sc, T.Group) }
    end
    local Pats = mv(T.Group, "getPatterns")
    Cands[#Cands + 1] = { "groupfocus", Pats and mv(Pats, "getFocusObject") }
    for _, Cd in ipairs(Cands) do
        if Cd[2] and paramValue(Cd[2], "getNameParameter") == M.pat then
            T.Pattern, T.Via = Cd[2], Cd[1]
            break
        end
    end
    if not T.Pattern and Pats then
        -- last resort (restores after a scene switch): walk the group's patterns, NI's PatternHelper idiom
        local P, Guard = mv(T.Group, "getFirstPattern"), 0
        while P ~= nil and Guard < 256 do
            Guard = Guard + 1
            if paramValue(P, "getNameParameter") == M.pat then T.Pattern, T.Via = P, "walk" break end
            P = mv(Pats, "getNext", P)
        end
    end
    if not T.Pattern then return nil, "pattern " .. M.pat .. " not reachable in group " .. str(M.g) end
    T.Start = paramValue(T.Pattern, "getStartParameter")
    T.Len = paramValue(T.Pattern, "getLengthParameter")
    if type(T.Start) ~= "number" or type(T.Len) ~= "number" or T.Len <= 0 then return nil, "pattern range unreadable" end
    T.End = T.Start + T.Len - 1
    local Sounds = mv(T.Group, "getSounds")
    local NS = Sounds and mv(Sounds, "size")
    if type(NS) ~= "number" or M.s >= NS then return nil, "sound gone" end
    T.Sound = mv(Sounds, "at", M.s)
    T.Set = T.Sound and cv("getSoundNoteEvents", T.Pattern, T.Sound, M.t, 1, M.n)
    local Size = T.Set and mv(T.Set, "size")
    if Size ~= 1 then return nil, "event set size " .. str(Size) end
    return T
end

-- Q6a is log-only in this spike: per-event setter candidates found by Q4 are listed, never called.

-- Puts the selection back to the snapshot and checks everything. Returns ok, detail.
-- Keep: the user's single selection is the marker itself; nothing was deselected, so nothing is re-selected.
local function restoreAfter(T, F0, Sel, TargetIsFocus, Keep)
    if not Keep then
        if not TargetIsFocus then c("deselectAll", App, T.Pattern, T.Group) end
        local F = focus()
        -- always clear first: selectEvents may add to a selection (Jam StepPage deselects before it selects)
        if F.Pattern and F.Group then c("deselectAll", App, F.Pattern, F.Group) end
        if #Sel == 1 then
            local Sounds = F.Group and mv(F.Group, "getSounds")
            local Snd = Sounds and F0.SoundIndex ~= nil and mv(Sounds, "at", F0.SoundIndex) or nil
            local Set = Snd and cv("getSoundNoteEvents", F.Pattern, Snd, Sel[1].t, 1, Sel[1].n)
            if Set then c("selectEvents", App, F.Pattern, F.Group, Snd, Set) end
        end
    end
    local F2 = focus()
    local NF2 = cv("numSelectedInPattern", App)
    local After = selectedInFocus(F2)
    local SameSel = (NF2 == #Sel and #After == #Sel)
    if SameSel and #Sel == 1 then SameSel = After[1].t == Sel[1].t and After[1].n == Sel[1].n end
    local NP2 = (not TargetIsFocus) and countSelected(T.Pattern, T.Group, T.Start, T.End) or 0
    local Ok = sameFocus(F0, F2) and SameSel and NP2 == 0
    return Ok, "focusSame=" .. str(sameFocus(F0, F2)) .. " focusSel=" .. str(NF2) .. "/" .. #Sel ..
               " targetSelLeft=" .. str(NP2)
end

local killRestore   -- forward

local function forgetMarker(M, Why)
    local K = markerKey(M)
    S.Markers[K] = nil
    S.Pending[K] = nil
    S.MarkersDirty = true
    log("MARK forgotten " .. K .. ": " .. Why .. "; the spike will not touch it again")
end

-- Returns "done", "defer", "unresolved", "off" plus a detail string.
local function flipMarker(M, Want, Why, Force)
    -- latched: only restores to 37 go on, and not even those if the latch says the setter itself is suspect
    if S.Q6Off and not Force and (Want ~= MARK_PROB or S.Q6OffSuspect) then return "off", "latched" end
    -- a marker loaded from markers.txt is never flipped away from 37 until the user's selection shows it at 37 again
    if M.loaded and Want ~= MARK_PROB then return "defer", "loaded marker not re-learned yet" end
    local T, Err = resolveTarget(M)
    if not T then return "unresolved", Err end
    local F0 = focus()
    local TargetIsFocus = (F0.GroupIndex == M.g and F0.PatternName == M.pat)
    local NF0 = cv("numSelectedInPattern", App)
    if type(NF0) ~= "number" then return "defer", "focus selection count unreadable" end
    if NF0 > 1 and not Force then
        return "defer", "user selection is " .. str(NF0) .. " events (only a single one is restorable)"
    end
    local Sel = {}
    if NF0 > 0 then
        if NF0 == 1 then Sel = selectedInFocus(F0) end
        if #Sel ~= 1 then
            if not Force then return "defer", "user selection is not one note of the focused sound" end
            Sel = {}
            log("FLIP " .. Why .. " forced: user selection of " .. str(NF0) .. " events will be cleared")
        end
    end
    -- the user's single selection is the marker itself: leave it selected, no deselect, no re-select
    local Keep = TargetIsFocus and #Sel == 1 and Sel[1].t == M.t and Sel[1].n == M.n and F0.SoundIndex == M.s
    local NP0 = nil
    if not TargetIsFocus then
        NP0 = countSelected(T.Pattern, T.Group, T.Start, T.End)
        if NP0 ~= 0 and not Force then return "defer", "target pattern has " .. str(NP0) .. " selected events" end
    end

    S.FlipCount = S.FlipCount + 1
    local N = S.FlipCount
    if N <= 5 or Force then
        -- written and flushed before the first native write, so a crash can be traced to this flip
        log("FLIP #" .. N .. " begin " .. markerKey(M) .. " want=" .. str(Want) .. " targetIsFocus=" ..
            str(TargetIsFocus) .. " via=" .. str(T.Via) .. " keepUserSel=" .. str(Keep) .. (Force and " FORCED" or ""))
        flush()
    end

    local R = {}
    local C0 = os.clock()
    local BodyOk, BodyErr = pcall(function()
        if NF0 > 0 and not Keep then
            R.Desel = c("deselectAll", App, F0.Pattern, F0.Group)
        end
        local Ok = c("selectEvents", App, T.Pattern, T.Group, T.Sound, T.Set)
        R.SelectOk = Ok
        local F1 = focus()
        R.FocusChanged = not sameFocus(F0, F1)
        R.NF1 = cv("numSelectedInPattern", App)
        R.NP1 = TargetIsFocus and R.NF1 or countSelected(T.Pattern, T.Group, T.Start, T.End)
        if not TargetIsFocus then
            R.NFP1 = F1.Pattern and countSelected(F1.Pattern, F1.Group, F1.Begin, F1.End) or 0
        end
        R.RB0 = cv("getSelProb", T.Song, T.Group, false)                     -- reader scoped by the target group?
        if not TargetIsFocus then R.RB0F = cv("getSelProb", F1.Song, F1.Group, false) end
        if R.FocusChanged then R.Abort = "focus changed to " .. focusString(F1) return end
        if not Ok then R.Abort = "selectEvents failed" return end
        if R.NP1 ~= 1 then R.Abort = "target selected count " .. str(R.NP1) .. " (want 1)" return end
        if TargetIsFocus and R.NF1 ~= 1 then R.Abort = "focus selected count " .. str(R.NF1) return end
        -- the native setter acts on "the selection": refuse unless the only selected event we know of is the target
        if not TargetIsFocus and R.NFP1 ~= 0 then R.Abort = "focused pattern selection " .. str(R.NFP1) .. " (want 0)" return end

        -- Check the current value before changing it. Focused: the reader is proven (spike 1), it is the truth.
        -- Non-focused: the focused pattern's selection is empty now, so a value 1..100 almost certainly comes from
        -- the target. Only an empty, -1 or 0 reading counts as "reader unusable" there.
        local RB0 = R.RB0
        local Valid = type(RB0) == "number" and RB0 >= 0 and RB0 <= 100
        local Base = M.applied
        local Usable = TargetIsFocus and Valid or (Valid and RB0 >= 1)
        if TargetIsFocus and not Valid then R.Abort = "focused reader unreadable " .. str(RB0) return end
        if Usable and RB0 ~= Base then
            if (Base == nil or M.unverified) and (RB0 == MARK_PROB or (TargetIsFocus and RB0 == 0)) then
                R.Adopted, Base = RB0, RB0      -- a value the spike itself produces: take it as the current one
            else
                R.Forget = "reader shows " .. str(RB0) .. " before the change, believed " .. str(Base) ..
                           (TargetIsFocus and " (focused reader)" or " (target group reader)")
                R.Abort = "forgot marker"
                return
            end
        end
        R.Base = Base

        -- Delta in the form proven on the device (Want - current, stays in range). Only an unknown current value
        -- uses -100 then +Want, logged as a probe: nobody has checked whether native clamps, rejects or wraps.
        if Base == nil then
            R.Probe = true
            log("FLIP #" .. N .. " PROBE delta -100 then +" .. str(Want) .. " (current value unknown) " .. markerKey(M))
            flush()
            R.M1 = c("modifySelProb", App, -100)
            R.RBmid = cv("getSelProb", T.Song, T.Group, false)
            if Want > 0 then R.M2 = c("modifySelProb", App, Want) end
        elseif Want ~= Base then
            R.M1 = c("modifySelProb", App, Want - Base)
        else
            R.M1 = "noop"
        end
        R.RB1 = cv("getSelProb", T.Song, T.Group, false)
        if not TargetIsFocus then R.RB1F = cv("getSelProb", F1.Song, F1.Group, false) end
        R.Modified = true
    end)
    local C1 = os.clock()
    local RestOk, RestOkV, RestDetail = pcall(restoreAfter, T, F0, Sel, TargetIsFocus, Keep)
    local Restored = RestOk and RestOkV
    if not RestOk then RestDetail = "restore error " .. str(RestOkV) end
    local C2 = os.clock()

    if not BodyOk then log("FLIP ERROR " .. str(BodyErr)) end
    log(string.format("FLIP #%d %s %s want=%d via=%s targetIsFocus=%s focusBefore=%s userSel=%s targetSelBefore=%s " ..
        "keep=%s desel=%s selectOk=%s focusChanged=%s nFocus=%s nTarget=%s nFocusPattern=%s rb0=%s rb0focus=%s " ..
        "base=%s adopted=%s probe=%s mod=%s/%s rbMid=%s rb1=%s rb1focus=%s abort=%s restored=%s (%s) " ..
        "cpu_flip=%.4f cpu_restore=%.4f%s",
        N, Why, markerKey(M), Want, str(T.Via), str(TargetIsFocus), focusString(F0), str(NF0), str(NP0),
        str(Keep), str(R.Desel), str(R.SelectOk), str(R.FocusChanged), str(R.NF1), str(R.NP1), str(R.NFP1),
        str(R.RB0), str(R.RB0F), str(R.Base), str(R.Adopted), str(R.Probe), str(R.M1), str(R.M2), str(R.RBmid),
        str(R.RB1), str(R.RB1F), str(R.Abort), str(Restored), str(RestDetail), C1 - C0, C2 - C1,
        Force and " FORCED" or ""))

    if R.Forget then forgetMarker(M, R.Forget) end

    -- The target-group reader counts as trustworthy only if, before the change, it showed the value the change
    -- started from (focused: always, it is proven; non-focused: only a verified belief it confirmed).
    -- Then it must show Want at the end, otherwise the setter did not act on the target.
    R.Trust = R.Modified and R.Base ~= nil and R.RB0 == R.Base and (TargetIsFocus or not M.unverified)
    local Mismatch = false
    if R.Modified then
        if R.Trust and R.RB1 == Want then
            M.applied, M.unverified = Want, false
        elseif R.Trust then
            Mismatch = true
            if type(R.RB1) == "number" and R.RB1 >= 0 and R.RB1 <= 100 then
                M.applied, M.unverified = R.RB1, false   -- what the trusted reader shows the note holds now
            else
                M.applied, M.unverified = nil, true
            end
        else
            M.applied, M.unverified = Want, true   -- no usable reader for this event: believed, not verified
        end
        S.MarkersDirty = true
        S.AbortStreak = 0
    end

    log("FLIP #" .. N .. " readerTrusted=" .. str(R.Trust) .. " mismatch=" .. str(Mismatch) ..
        " now applied=" .. str(M.applied) ..
        (M.unverified and " (unverified: listen, or select the note with its group focused)" or " (verified)"))

    if not Force then
        local Reason = (not BodyOk and "flip error") or (R.FocusChanged and "FOCUS CHANGED") or
                       ((not Restored) and "RESTORE FAILED") or (Mismatch and ("READ-BACK MISMATCH rb0=" .. str(R.RB0) ..
                       " mid=" .. str(R.RBmid) .. " end=" .. str(R.RB1) .. " (setter did not reach the target)")) or nil
        if not Reason and R.Abort and not R.Forget then
            S.AbortStreak = S.AbortStreak + 1
            if S.AbortStreak >= 3 then Reason = "3 aborts in a row (" .. R.Abort .. ")" end
        end
        if Reason and not S.Q6Off then
            S.Q6Off = true
            S.Q6OffSuspect = Mismatch
            S.Pending = {}
            log("!!!!! Q6 FLIPS LATCHED OFF: " .. Reason .. ". Restoring markers to 37 through the kill path. !!!!!")
            flush()
            killRestore("latch")
        elseif Reason and not S.Q6OffSuspect then
            -- a restore while latched went wrong as well: no more restores except the kill switch
            S.Q6OffSuspect = true
            log("!!!!! Q6 restore while latched failed: " .. Reason .. ". Only the kill switch restores now. !!!!!")
            flush()
        end
    end
    return "done", R.Abort or "ok"
end

local function runPending()
    local Playing = S.Playing
    for K, P in pairs(S.Pending) do   -- our own table
        local M = S.Markers[K]
        if not M then
            S.Pending[K] = nil
        elseif P.Want ~= MARK_PROB and not Playing then
            S.Pending[K] = nil         -- 0 only while the transport plays
        elseif M.applied == P.Want and not M.unverified then
            S.Pending[K] = nil
        elseif S.Tick >= P.NotBefore then
            local Res, Detail = flipMarker(M, P.Want, P.Why, false)
            if Res == "done" or Res == "off" then
                S.Pending[K] = nil
            else
                P.NotBefore = S.Tick + (Res == "defer" and 10 or 100)
                local Msg = "FLIP " .. Res:upper() .. " " .. K .. " " .. str(Detail)
                if Msg ~= S.LastDefer or S.Tick - S.LastDeferTick >= 250 then
                    log(Msg)
                    S.LastDefer, S.LastDeferTick = Msg, S.Tick
                end
            end
            return   -- at most one flip attempt per tick
        end
    end
end

killRestore = function(Why)
    local Left = {}
    if S.Q6OffSuspect then
        -- the setter just failed to reach its target: never run it again, list the markers for repair by hand
        for K, M in pairs(S.Markers) do
            if M.applied ~= MARK_PROB or M.unverified then Left[#Left + 1] = K .. " (believed " .. str(M.applied) .. ")" end
        end
        log("KILL (" .. Why .. ") setter is SUSPECT: no flips. Set these to 37 by hand on Events page 2: " ..
            (#Left > 0 and table.concat(Left, " ") or "none"))
        flush()
        return
    end
    for K, M in pairs(S.Markers) do
        if M.applied ~= MARK_PROB or M.unverified then
            local Ok, Res, Detail = pcall(flipMarker, M, MARK_PROB, "kill-" .. Why, true)
            if not Ok then log("KILL restore error " .. str(Res)) end
            -- a marker forgotten during the restore (the user changed it) is not ours any more: not "left"
            if not Ok or (S.Markers[K] ~= nil and (Res ~= "done" or M.applied ~= MARK_PROB)) then
                Left[#Left + 1] = K .. " (" .. str(Ok and Detail or Res) .. ")"
            end
        end
    end
    S.MarkersDirty = true
    pcall(writeMarkers)
    if #Left > 0 then
        log("KILL left " .. #Left .. " markers NOT verified at 37 (check them on Events page 2 by hand): " .. table.concat(Left, " "))
    end
    log("KILL restore (" .. Why .. ") done, " .. #Left .. " left")
    if #Left == 0 and Why == "off" then
        -- clean: nothing to restore after a RELOAD, so markers.txt must not carry these keys into another project
        S.Markers = {}
        pcall(function() os.remove(MARK_PATH) end)
        log("KILL clean: markers.txt removed")
    end
    flush()
end

------------------------------------------------------------------------------------------------------------------------
-- Q5: per-group playback
------------------------------------------------------------------------------------------------------------------------

-- Fresh per call; holds userdata only for the current tick.
local function playContext()
    local C = { Song = cv("getFocusSong", App) }
    if not C.Song then return nil end
    C.Groups = mv(C.Song, "getGroups")
    C.NGroups = C.Groups and mv(C.Groups, "size") or 0
    C.Idea = cv("isIdeaSpacePlaying", C.Song) == true
    C.PlayPos = cv("getPlayPosition", App)
    if C.Idea then
        C.Mode = "idea"
        C.Scene = mv(C.Song, "getIdeaSpacePlayingScene")
    else
        C.Mode = "song"
        C.Section = cv("getPlayingSection", App)
        C.Scene = C.Section and mv(C.Section, "getScene")
        C.SectionName = C.Section and cv("sectionName", C.Section)
    end
    C.SceneName = paramValue(C.Scene, "getNameParameter")
    local Scenes = C.Scene and mv(C.Song, "getScenes")
    C.SceneIndex = Scenes and mv(Scenes, "calcIndex", C.Scene)
    C.TicksPerBar = mv(C.Song, "getTicksPerBar")
    return C
end

local function groupPattern(C, G)
    if C.Idea then return cv("getPlayingPattern", C.Song, G), "playing" end
    return C.Scene and cv("sceneGetPattern", C.Scene, G), "section"
end

local function markersIn(GroupIndex, PatternName)
    local L = {}
    if not tagged(PatternName) then return L end
    for _, M in pairs(S.Markers) do
        if M.g == GroupIndex and M.pat == PatternName then L[#L + 1] = M end
    end
    return L
end

-- Events in (From, To] just played in pass Pass: set them up for pass Pass + 1 (odd passes 37, even passes 0).
local function crossed(I, St, From, To, Pass)
    for _, M in ipairs(markersIn(I, St.Name)) do
        if M.t > From and M.t <= To then
            local Next = Pass + 1
            queueWant(M, (Next % 2 == 1) and MARK_PROB or 0, "pass" .. Next)
        end
    end
end

local function onReset(I, St, Why)
    for _, M in pairs(S.Markers) do
        if M.g == I then
            if M.pat == St.Name and S.Playing then
                queueWant(M, MARK_PROB, "arm-" .. Why)    -- pass 1 plays the note
            elseif M.applied ~= MARK_PROB or M.unverified then
                queueWant(M, MARK_PROB, "left-" .. Why)   -- its pattern stopped playing in this group
            end
        end
    end
end

local function updateGroup(C, I, Full)
    local G = mv(C.Groups, "at", I)
    if not G then return end
    local P, Via = groupPattern(C, G)
    local Name = P and paramValue(P, "getNameParameter")
    local St = S.Groups[I]
    if not Full and (not St or St.Name ~= Name) then return end   -- fast path follows known patterns only
    local Start = P and paramValue(P, "getStartParameter")
    local Len = P and paramValue(P, "getLengthParameter")
    local Key = C.Mode .. "|" .. str(C.SceneIndex) .. "|" .. str(C.SceneName) .. "|" .. str(C.SectionName) .. "|" ..
                str(Name) .. "|" .. str(Start) .. "|" .. str(Len)
    if not St or St.Key ~= Key then
        local ViaScene = ""
        if C.Idea and C.Scene and P then
            local SP = cv("sceneGetPattern", C.Scene, G)
            ViaScene = " sceneAccessSame=" .. str(SP ~= nil and paramValue(SP, "getNameParameter") == Name)
        end
        log(string.format("G%d CHANGE %s -> mode=%s scene=%s(#%s) section=%s pattern=%s start=%s len=%s via=%s%s playing=%s playPos=%s",
            I + 1, St and str(St.Name) or "-", C.Mode, str(C.SceneName), str(C.SceneIndex), str(C.SectionName),
            str(Name), str(Start), str(Len), Via, ViaScene, str(S.Playing), str(C.PlayPos)))
        St = { Key = Key, Name = Name, Start = Start, Len = Len, Pass = 1, LastPos = nil, AnchorPos = C.PlayPos }
        S.Groups[I] = St
        onReset(I, St, "change")
    end
    if not P or not S.Playing or type(Start) ~= "number" or type(Len) ~= "number" or Len <= 0 then return end
    if type(C.PlayPos) ~= "number" then return end
    local Pos, Valid
    if C.Idea then
        -- the only context NI uses it in (TouchstripControllerMK3): Idea Space playing, getPlayingPattern's result
        Pos = cv("patternPos", C.Song, P, C.PlayPos)
        Valid = type(Pos) == "number" and Pos ~= A.INV and Pos >= Start and Pos < Start + Len
    else
        -- Song mode: estimate only. Section start = play position when the section was first seen, rounded down
        -- to a bar. NI never calls patternCurrentPlayPosition outside Idea Space, so the native value is probed
        -- only with the TrigCond2/songpos flag file, once per section change and group, logged and flushed first;
        -- the first invalid result stops the probe for the session. The estimate is used either way.
        local Anchor = St.AnchorPos or C.PlayPos
        if type(C.TicksPerBar) == "number" and C.TicksPerBar > 0 then Anchor = Anchor - (Anchor % C.TicksPerBar) end
        local Est = Start + ((C.PlayPos - Anchor) % Len)
        if S.SongPosFlag and not S.SongPosDead and not St.SongProbed then
            St.SongProbed = true
            log("G" .. (I + 1) .. " SONGPOS probe patternCurrentPlayPosition section=" .. str(C.SectionName) ..
                " pattern=" .. str(Name) .. " playPos=" .. str(C.PlayPos))
            flush()
            local NPos = cv("patternPos", C.Song, P, C.PlayPos)
            local NValid = type(NPos) == "number" and NPos ~= A.INV and NPos >= Start and NPos < Start + Len
            log("G" .. (I + 1) .. " SONGPOS native=" .. str(NPos) .. " valid=" .. str(NValid) .. " estimate=" .. str(Est))
            if not NValid then
                S.SongPosDead = true
                log("SONGPOS native invalid: no more probes this session")
            end
        elseif Full and S.Tick % 50 == 0 then
            log("G" .. (I + 1) .. " SONGPOS estimate=" .. str(Est) .. " playPos=" .. str(C.PlayPos))
        end
        Pos, Valid = Est, true
    end
    if not Valid then
        if Full and S.Tick % 250 == 0 then log("G" .. (I + 1) .. " POS invalid " .. str(Pos)) end
        return
    end
    local Last = St.LastPos
    if Last == nil then
        -- first position after a reset: events in the first eighth note count as crossed
        Last = (Pos - Start < 480) and (Start - 1) or Pos
    end
    if Pos < Last then
        crossed(I, St, Last, Start + Len - 1, St.Pass)
        St.Pass = St.Pass + 1
        log(string.format("G%d %s pass=%d (wrap last=%s pos=%s len=%s)", I + 1, str(Name), St.Pass, str(Last), str(Pos), str(Len)))
        crossed(I, St, Start - 1, Pos, St.Pass)
    elseif Pos > Last then
        crossed(I, St, Last, Pos, St.Pass)
    end
    St.LastPos = Pos
end

local function playbackTick()
    local Playing = isPlaying()
    if Playing ~= S.Playing then
        S.Playing = Playing
        log((Playing and "PLAY start" or "STOP") .. " playPos=" .. str(cv("getPlayPosition", App)))
        for I, St in pairs(S.Groups) do
            St.Pass, St.LastPos, St.AnchorPos = 1, nil, cv("getPlayPosition", App)
            if Playing then onReset(I, St, "play") end
        end
        if not Playing then
            for _, M in pairs(S.Markers) do
                if M.applied ~= MARK_PROB or M.unverified then queueWant(M, MARK_PROB, "stop") end
            end
        end
    end
    local Full = (S.Tick % FULL_SCAN_TICKS == 0)
    if not Full and not Playing then return end
    if not Full then
        -- fast path only when a group plays a pattern with a marker
        local Any = false
        for I, St in pairs(S.Groups) do
            if #markersIn(I, St.Name) > 0 then Any = true break end
        end
        if not Any then return end
    end
    local C0 = os.clock()
    local C = playContext()
    if not C then return end
    if Full then
        for I in pairs(S.Groups) do
            if I >= C.NGroups then S.Groups[I] = nil log("G" .. (I + 1) .. " gone") end
        end
        for I = 0, C.NGroups - 1 do updateGroup(C, I, true) end
    else
        for I, St in pairs(S.Groups) do
            if I < C.NGroups and #markersIn(I, St.Name) > 0 then updateGroup(C, I, false) end
        end
    end
    local Cpu = os.clock() - C0
    if Full and Cpu > S.MaxScanCpu then S.MaxScanCpu = Cpu end
end

------------------------------------------------------------------------------------------------------------------------
-- Kill switch and timer
------------------------------------------------------------------------------------------------------------------------

local function shutdown(Why)
    log("KILL " .. Why .. ": restoring markers to 37, then inert")
    S.Pending = {}
    killRestore("off")
    S.Active = false
    flush()
end

local function onTick()
    S.Tick = S.Tick + 1
    if not S.Started then
        S.Started = true
        log("=== TrigCond2Spike start ===")
        resolveApi()
        S.SongPosFlag = fileExists(DIR .. "songpos")
        log("SONGPOS native probe in song mode: " .. (S.SongPosFlag and "ON (TrigCond2/songpos present)" or "off"))
        loadMarkers()
        local F = focus()
        log("START focus " .. focusString(F) .. " playing=" .. str(isPlaying()))
        flush()
        return
    end

    local Now = os.time()
    if S.RateSec == nil then S.RateSec = Now end
    S.RateTicks = S.RateTicks + 1
    if Now - S.RateSec >= 10 then
        log(string.format("TIMER %.1f ticks/s over %d s; max cpu per tick %.4f s, per full scan %.4f s (process cpu: upper bound)",
            S.RateTicks / (Now - S.RateSec), Now - S.RateSec, S.MaxTickCpu, S.MaxScanCpu))
        S.RateSec, S.RateTicks, S.MaxTickCpu, S.MaxScanCpu = Now, 0, 0, 0
    end

    if S.Tick % 100 == 0 and fileExists(OFF_PATH) then
        shutdown("off file appeared")
        return
    end

    if S.Tick % 5 == 2 then q4Step() end
    playbackTick()
    if S.Tick % 10 == 7 then learnTick() end
    runPending()
    if S.MarkersDirty and S.Tick - S.MarkersWritten >= 50 then writeMarkers() end
    if S.Tick % 50 == 0 then flush() end
end

local OrigTimer = MaschineControllerMH1071.onControllerTimer

function MaschineControllerMH1071:onControllerTimer(...)
    local R = table.pack(OrigTimer(self, ...))
    if S.Active then
        local C0 = os.clock()
        local Ok, Err = pcall(onTick)
        local Cpu = os.clock() - C0
        if Cpu > S.MaxTickCpu then S.MaxTickCpu = Cpu end
        if not Ok then
            S.Active = false
            log("TIMER ERROR " .. str(Err) .. " -> spike latched off. Markers may be left at 0: RELOAD WITHOUT the off " ..
                "file (the load path queues a restore to 37 from markers.txt), or set them back to 37 by hand")
            pcall(writeMarkers)
            flush()
        end
    end
    return table.unpack(R, 1, R.n)
end

log("=== TrigCond2Spike loaded (hooks wait for first timer tick) ===")
flush()
return true
