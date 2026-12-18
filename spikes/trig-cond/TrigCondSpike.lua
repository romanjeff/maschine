-- TrigCondSpike.lua - THROWAWAY feasibility spike for Elektron-style trig conditions on the Maschine+.
-- Not product code. Answers three questions by writing a log on the SD card:
--   Q1 UI: a CONDITION control on Events page 2, stored in a sidecar file.
--   Q2 Execution: play position, pass counter, per-event probability flips.
--   Q3 Side effects: undo availability and the project's "changed" state around flips.
-- Opt-in: does nothing unless the folder /run/media/mmcblk0p1/TrigCond/ exists.
-- Kill switch: if /run/media/mmcblk0p1/TrigCond/off exists at load, nothing is hooked;
--              if it appears while running, the spike puts user probabilities back and goes inert.
-- Every hook body runs in pcall; the first error in a hook latches that hook off and is logged.
-- Tag: the spike only reads, stores or changes anything for a pattern whose name starts with TAG
--      (the user renames the test pattern), so opening any other project changes nothing.

local DIR = "/run/media/mmcblk0p1/TrigCond/"
local LOG_PATH = DIR .. "log.txt"
local SIDECAR_PATH = DIR .. "conditions.txt"
local OFF_PATH = DIR .. "off"
local TAG = "TCSPIKE"

local function tagged(PatternName)
    return type(PatternName) == "string" and PatternName:sub(1, #TAG) == TAG
end

local function fileExists(Path)
    local F = io.open(Path, "r")
    if F then F:close() return true end
    return false
end

if fileExists(OFF_PATH) then
    print("TrigCondSpike: " .. OFF_PATH .. " exists, spike is inert")
    return true
end

local LogFile = io.open(LOG_PATH, "a")
if not LogFile then
    print("TrigCondSpike: cannot open " .. LOG_PATH .. " (folder missing?), spike is inert")
    return true
end

------------------------------------------------------------------------------------------------------------------------
-- State and logging
------------------------------------------------------------------------------------------------------------------------

local S = {
    Tick = 0,
    Active = true,          -- whole spike
    UiOk = true,            -- Events page hooks
    Started = false,        -- first-tick setup done
    Lines = 0,
    Entries = {},           -- key -> entry
    Dirty = false,          -- sidecar needs writing
    LastWrite = 0,
    Playing = false,
    Pass = 0,
    LastPos = nil,
    PatternKey = nil,
    NeedsArm = true,
    Pre = {},               -- sound index -> last condition result (PRE)
    Queue = {},             -- pending flips
    SelCacheTick = -1,
    SelCache = nil,
    RateSec = nil, RateTicks = 0, RateLogged = 0,
    Obs = {},               -- Q3 observed values
    Variant = {},           -- which argument variant of a guessed call worked
    FlipCount = 0,
    Q2Off = false,          -- latched after a RESTORE MISMATCH or a flip error: no more Q2 flips
    UntagLogged = nil,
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
-- Safe access helpers: nothing is called unless it resolved to a function
------------------------------------------------------------------------------------------------------------------------

-- Resolves a dotted path such as "NI.DATA.TransportAccess.calcPatternPosition".
-- Indexing a missing global throws on this device, so the walk runs in pcall.
local function resolve(Path)
    local Ok, V = pcall(function()
        local T = _G
        for Part in Path:gmatch("[^%.]+") do T = T[Part] end
        return T
    end)
    if Ok then return V end
    return nil
end

local A = {}        -- resolved functions
local Missing = {}  -- names that did not resolve to a function

local function need(Name, Path)
    local V = resolve(Path)
    if type(V) == "function" then
        A[Name] = V
    else
        Missing[#Missing + 1] = Path .. " (" .. type(V) .. ")"
    end
end

-- Calls Obj:Name(...) only if the method is a function. Returns ok, value.
local function m(Obj, Name, ...)
    if Obj == nil then return false, "nil object" end
    local Args = table.pack(...)
    return pcall(function()
        local F = Obj[Name]
        if type(F) ~= "function" then error("method " .. Name .. " is " .. type(F)) end
        return F(Obj, table.unpack(Args, 1, Args.n))
    end)
end

-- Like m, but returns only the value (nil on failure).
local function mv(Obj, Name, ...)
    local Ok, V = m(Obj, Name, ...)
    if Ok then return V end
    return nil
end

-- Calls A[Name](...) if it resolved. Returns ok, value.
local function c(Name, ...)
    local F = A[Name]
    if not F then return false, "missing " .. Name end
    return pcall(F, ...)
end

local function cv(Name, ...)
    local Ok, V = c(Name, ...)
    if Ok then return V end
    return nil
end

local function resolveApi()
    -- Names below are all used by NI's own 3.7.3 scripts (see README for where), unless marked GUESS.
    need("getFocusEventPattern", "NI.DATA.StateHelper.getFocusEventPattern")
    need("getFocusGroup", "NI.DATA.StateHelper.getFocusGroup")
    need("getFocusGroupIndex", "NI.DATA.StateHelper.getFocusGroupIndex")
    need("getFocusSong", "NI.DATA.StateHelper.getFocusSong")
    need("getFocusSound", "NI.DATA.StateHelper.getFocusSound")
    need("getFocusSoundIndex", "NI.DATA.StateHelper.getFocusSoundIndex")
    need("getFocusSoundSequence", "NI.DATA.StateHelper.getFocusSoundSequence")
    need("getRangeBegin", "NI.DATA.StateHelper.getFocusPatternActiveRangeBegin")
    need("getRangeEnd", "NI.DATA.StateHelper.getFocusPatternActiveRangeEnd")
    need("getFocusPatternLength", "NI.DATA.StateHelper.getFocusPatternLength")
    need("numSelectedInPattern", "NI.DATA.EventPatternTools.getNumSelectedNoteEventsInPatternRange")
    need("getSelProb", "NI.DATA.EventPatternTools.getSelectedNoteEventsProbability")
    need("modifySelProb", "NI.DATA.EventPatternTools.modifySelectedNoteEventsProbability")
    need("getSelPos", "NI.DATA.EventPatternTools.getSelectedNoteEventPosition")
    need("getSelPitch", "NI.DATA.EventPatternTools.getSelectedNoteEventsPitch")
    need("getNoteEventByNote", "NI.DATA.EventPatternTools.getNoteEventByNote")
    need("selectNoteEventsInTime", "NI.DATA.EventPatternTools.selectNoteEventsInTime")
    need("firstSelTime", "NI.DATA.SequenceAlgorithms.getFirstSelectedNoteEventInRangeTime")
    need("lastSelTime", "NI.DATA.SequenceAlgorithms.getLastSelectedNoteEventInRangeTime")
    need("numSelInRange", "NI.DATA.SequenceAlgorithms.getNumSelectedNoteEventsInRange")
    need("invalidTick", "NI.DATA.SequenceAlgorithms.invalidTick")
    need("getSoundNoteEvents", "NI.DATA.EventPatternAccess.getSoundNoteEvents")
    need("selectEvents", "NI.DATA.SelectionAccess.selectEvents")
    need("deselectAll", "NI.DATA.SelectionAccess.deselectAllEvents")
    need("calcPatternPosition", "NI.DATA.TransportAccess.calcPatternPosition")
    need("setFocusSound", "NI.DATA.GroupAccess.setFocusSound")

    A.COND_GREATER = resolve("NI.DATA.EventPatternTools.COND_GREATER")
    if A.COND_GREATER == nil then Missing[#Missing + 1] = "NI.DATA.EventPatternTools.COND_GREATER" end
    A.COND_GREATER_EQUAL = resolve("NI.DATA.EventPatternTools.COND_GREATER_EQUAL")
    if A.COND_GREATER_EQUAL == nil then Missing[#Missing + 1] = "NI.DATA.EventPatternTools.COND_GREATER_EQUAL" end
    A.NPOS = resolve("NPOS")   -- global used by StepHelper: `PatternPos ~= NPOS`
    log("NPOS=" .. str(A.NPOS))

    log("API resolved; missing: " .. (#Missing == 0 and "none" or table.concat(Missing, ", ")))
end

------------------------------------------------------------------------------------------------------------------------
-- Conditions
------------------------------------------------------------------------------------------------------------------------

local CONDS = { "OFF", "FIRST", "!FIRST", "PRE", "!PRE" }
for B = 2, 8 do
    for Aa = 1, B do
        CONDS[#CONDS + 1] = Aa .. ":" .. B
        CONDS[#CONDS + 1] = "!" .. Aa .. ":" .. B
    end
end
local CondIndex = {}
for I, Name in ipairs(CONDS) do CondIndex[Name] = I end

-- Returns result, updatesPre. Pass is 1-based. Pre is the last result on this sound, or nil.
local function evalCond(Cond, Pass, Pre)
    local Neg = Cond:sub(1, 1) == "!"
    local Base = Neg and Cond:sub(2) or Cond
    local R, UpdatesPre = false, true
    if Base == "FIRST" then
        R = Pass == 1
    elseif Base == "PRE" then
        R = Pre == true          -- no previous conditioned note yet counts as false (design question)
        UpdatesPre = false       -- PRE does not feed the next PRE (assumed Elektron behaviour, to confirm)
    else
        local Aa, B = Base:match("^(%d+):(%d+)$")
        Aa, B = tonumber(Aa), tonumber(B)
        if Aa and B then R = ((Pass - 1) % B) + 1 == Aa end
    end
    if Neg then R = not R end
    return R, UpdatesPre
end

------------------------------------------------------------------------------------------------------------------------
-- Model access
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
    local NameParam = F.Pattern and mv(F.Pattern, "getNameParameter")
    F.PatternName = NameParam and mv(NameParam, "getValue") or nil
    if F.Pattern and F.GroupIndex then
        F.PatternKey = "g" .. str(F.GroupIndex) .. "|" .. str(F.PatternName)
    end
    F.Tagged = tagged(F.PatternName)
    return F
end

local function keyOf(G, PatternName, SoundIndex, Tick, Note)
    return "g" .. str(G) .. "|" .. str(PatternName) .. "|s" .. str(SoundIndex) .. "|t" .. str(Tick) .. "|n" .. str(Note)
end

local function isPlaying()
    local W = mv(App, "getWorkspace")
    local P = W and mv(W, "getPlayingParameter")
    return P and mv(P, "getValue") == true
end

local function readSelProb(F)
    return cv("getSelProb", F.Song, F.Group, false)
end

-- Notes at exactly Tick that are selected (SelectedOnly = true) or any (false).
-- GUESS: getNoteEventByNote(Seq, Begin, End, Note, SelectedOnly, Cond) returns the nearest event whose note
-- satisfies Cond relative to Note. Whether End is inclusive is unknown: variant "tt" uses (t, t),
-- variant "t1" uses (t, t + 1). The first variant that finds a note is kept and logged.
local function notesAt(Seq, Tick, SelectedOnly)
    local function walk(EndTick)
        -- Same argument ranges as NI's EventsHelper: note 0..127 only. First call: >= 0, then > last found.
        local Out, Guard = {}, 0
        if A.COND_GREATER_EQUAL == nil or A.COND_GREATER == nil then return Out end
        local Note, Cond = 0, A.COND_GREATER_EQUAL
        while Guard < 128 do
            Guard = Guard + 1
            local Ev = cv("getNoteEventByNote", Seq, Tick, EndTick, Note, SelectedOnly, Cond)
            if not Ev then break end
            local N = mv(Ev, "getNote")
            if type(N) ~= "number" or N < Note or (Cond == A.COND_GREATER and N == Note) then break end
            Out[#Out + 1] = N
            if N >= 127 then break end
            Note, Cond = N, A.COND_GREATER
        end
        return Out
    end
    if S.Variant.NoteRange == "t1" then return walk(Tick + 1) end
    local Out = walk(Tick)
    if #Out > 0 then
        if not S.Variant.NoteRange then S.Variant.NoteRange = "tt"; log("PROBE getNoteEventByNote range variant (t,t) works") end
        return Out
    end
    if S.Variant.NoteRange == "tt" then return Out end
    Out = walk(Tick + 1)
    if #Out > 0 and not S.Variant.NoteRange then
        S.Variant.NoteRange = "t1"
        log("PROBE getNoteEventByNote range variant (t,t+1) works, (t,t) found nothing")
    end
    return Out
end

-- Enumerates the selected note events of the focused sound: list of {t, n}.
local function selectedInFocus(F)
    local Out = {}
    if not F.Seq or not F.Begin or not F.End then return Out end
    local Inv = cv("invalidTick")
    local T = cv("firstSelTime", F.Seq, F.Begin, F.End)
    local Guard = 0
    while type(T) == "number" and T ~= Inv and T <= F.End and Guard < 256 do
        Guard = Guard + 1
        for _, N in ipairs(notesAt(F.Seq, T, true)) do Out[#Out + 1] = { t = T, n = N } end
        if T >= F.End then break end   -- never pass an inverted range (NI never does)
        local Next = cv("firstSelTime", F.Seq, T + 1, F.End)
        if Next == T then break end
        T = Next
    end
    return Out
end

local function selectedCached(F)
    if S.SelCacheTick ~= S.Tick then
        S.SelCache = selectedInFocus(F)
        S.SelCacheTick = S.Tick
    end
    return S.SelCache
end

------------------------------------------------------------------------------------------------------------------------
-- Sidecar file
------------------------------------------------------------------------------------------------------------------------
-- One line per conditioned event: group, sound, tick, note, userProb, cond, pattern name (rest of line).

local function loadSidecar()
    local F = io.open(SIDECAR_PATH, "r")
    if not F then log("SIDECAR none yet") return end
    local Count = 0
    for Line in F:lines() do
        local G, Sd, T, N, P, Cond, Name = Line:match("^(%-?%d+)\t(%-?%d+)\t(%-?%d+)\t(%-?%d+)\t(%-?%d+)\t(%S+)\t(.*)$")
        if G and CondIndex[Cond] and tagged(Name) then
            local E = { g = tonumber(G), s = tonumber(Sd), t = tonumber(T), n = tonumber(N), userProb = tonumber(P),
                        cond = Cond, pat = Name, applied = nil }
            S.Entries[keyOf(E.g, E.pat, E.s, E.t, E.n)] = E
            Count = Count + 1
        end
    end
    F:close()
    log("SIDECAR loaded " .. Count .. " entries")
end

local function writeSidecar()
    local F = io.open(SIDECAR_PATH, "w")
    if not F then log("SIDECAR cannot write") return end
    local Count = 0
    for _, E in pairs(S.Entries) do
        F:write(table.concat({ str(E.g), str(E.s), str(E.t), str(E.n), str(E.userProb), E.cond, str(E.pat) }, "\t"), "\n")
        Count = Count + 1
    end
    F:close()
    S.Dirty = false
    S.LastWrite = S.Tick
    log("SIDECAR written " .. Count .. " entries")
end

------------------------------------------------------------------------------------------------------------------------
-- Q3 observation
------------------------------------------------------------------------------------------------------------------------

-- WithProjectChanged: also call App:hasProjectChanged (GUESS: name list only, no NI script uses it, cost
-- unknown), so it is called only at start and around flips, never in the 5 Hz poll.
local function observe(WithProjectChanged)
    local TM = mv(App, "getTransactionManager")
    local SC = mv(App, "getStateCache")
    local O = {
        canUndo = str(mv(TM, "canUndo")),
        canUndoMarker = str(mv(TM, "canUndoMarker")),
        hasProjectChanged = "notpolled",
        isCurrentProjectChanged = str(mv(SC, "isCurrentProjectChanged")), -- per-tick change flag (Jam uses it)
    }
    if WithProjectChanged then
        local C0 = os.clock()
        O.hasProjectChanged = str(mv(App, "hasProjectChanged"))
        if not S.HpcTimed then
            S.HpcTimed = true
            log(string.format("PROBE hasProjectChanged first call process_cpu=%.4f s", os.clock() - C0))
        end
    end
    return O
end

local function obsString(O)
    return "canUndo=" .. O.canUndo .. " canUndoMarker=" .. O.canUndoMarker ..
           " hasProjectChanged=" .. O.hasProjectChanged .. " isCurrentProjectChanged=" .. O.isCurrentProjectChanged
end

local function pollObserve()
    local O = observe()
    local Changed = false
    for K, V in pairs(O) do
        -- isCurrentProjectChanged is a per-tick flag; log only when true
        if K == "isCurrentProjectChanged" then
            if V == "true" then Changed = true end
        elseif K ~= "hasProjectChanged" and S.Obs[K] ~= V then
            Changed = true
        end
    end
    if Changed then log("Q3 " .. obsString(O)) end
    S.Obs = O
end

------------------------------------------------------------------------------------------------------------------------
-- Selection snapshot and restore (only selection-based probability setters exist)
------------------------------------------------------------------------------------------------------------------------

local function eventSet(F, Sound, Tick, Note)
    local Len = S.Variant.SetLen or 0
    local Set = cv("getSoundNoteEvents", F.Pattern, Sound, Tick, Len, Note)
    local Size = Set and mv(Set, "size")
    if (not Size or Size == 0) and not S.Variant.SetLen then
        Set = cv("getSoundNoteEvents", F.Pattern, Sound, Tick, 1, Note)
        Size = Set and mv(Set, "size")
        if Size and Size > 0 then S.Variant.SetLen = 1; log("PROBE getSoundNoteEvents needs length 1 (0 found nothing)") end
    elseif Size and Size > 0 and not S.Variant.SetLen then
        S.Variant.SetLen = 0
        log("PROBE getSoundNoteEvents length 0 finds the event")
    end
    return Set, Size
end

-- Returns snapshot or nil, reason. Only a selection that lies entirely in the focused sound can be restored.
local function snapshot(F)
    local Total = cv("numSelectedInPattern", App)
    local Sel = selectedInFocus(F)
    if type(Total) == "number" and Total ~= #Sel then
        return nil, "selection outside focused sound or not enumerable (total " .. str(Total) .. ", enumerated " .. #Sel .. ")"
    end
    return { Sel = Sel, FocusIndex = F.SoundIndex }
end

local function sameSelection(A1, B1)
    if #A1 ~= #B1 then return false end
    local Set = {}
    for _, E in ipairs(A1) do Set[str(E.t) .. ":" .. str(E.n)] = true end
    for _, E in ipairs(B1) do if not Set[str(E.t) .. ":" .. str(E.n)] then return false end end
    return true
end

local function restore(Snap)
    local F = focus()
    -- focus sound first, so the focused-sound readers below see the right sequence
    if Snap.FocusIndex ~= nil and F.SoundIndex ~= Snap.FocusIndex then
        local Sounds = F.Group and mv(F.Group, "getSounds")
        local Sound = Sounds and mv(Sounds, "at", Snap.FocusIndex)
        local Ok, Err = c("setFocusSound", App, F.Group, Sound, false)
        log("RESTORE focus sound " .. str(F.SoundIndex) .. " -> " .. str(Snap.FocusIndex) .. " ok=" .. str(Ok) .. (Ok and "" or " " .. str(Err)))
        F = focus()
    end
    local Sel = Snap.Sel
    local Method
    if #Sel == 0 then
        c("deselectAll", App, F.Pattern, F.Group)
        Method = "deselectAll"
    elseif #Sel == 1 then
        local Sounds = mv(F.Group, "getSounds")
        local Sound = Sounds and mv(Sounds, "at", F.SoundIndex)
        local Set = eventSet(F, Sound, Sel[1].t, Sel[1].n)
        c("selectEvents", App, F.Pattern, F.Group, Sound, Set)
        Method = "selectEvents(1)"
    else
        local TMin, TMax = math.huge, -math.huge
        for _, E in ipairs(Sel) do TMin = math.min(TMin, E.t); TMax = math.max(TMax, E.t) end
        c("selectNoteEventsInTime", App, F.Seq, TMin, TMax)
        Method = "selectNoteEventsInTime(" .. str(TMin) .. "," .. str(TMax) .. ")"
    end
    local After = selectedInFocus(focus())
    local Same = sameSelection(Sel, After)
    log("RESTORE selection via " .. Method .. " " .. (Same and "OK" or ("MISMATCH want " .. #Sel .. " got " .. #After)))
    return Same
end

------------------------------------------------------------------------------------------------------------------------
-- Flip: set the probability of one specific event
------------------------------------------------------------------------------------------------------------------------

-- Force (kill switch only): if the selection cannot be snapshotted, change the probability anyway and leave
-- the selection changed, because a note left at 0 % is worse than a lost selection.
-- Returns handled (false = deferred).
local function flip(E, Want, Why, Force)
    if S.Q2Off and not Force then return true end
    local F = focus()
    if not tagged(E.pat) then log("FLIP skip untagged pattern " .. str(E.pat)) return true end
    if F.PatternKey ~= ("g" .. str(E.g) .. "|" .. str(E.pat)) then
        log("FLIP skip " .. Why .. " pattern not focused: " .. str(F.PatternKey))
        return true
    end
    local Sounds = F.Group and mv(F.Group, "getSounds")
    local Sound = Sounds and mv(Sounds, "at", E.s)
    if not Sound then log("FLIP skip no sound " .. str(E.s)) return true end
    local Set, Size = eventSet(F, Sound, E.t, E.n)
    if Size ~= 1 then
        log("FLIP skip event set size " .. str(Size) .. " for " .. keyOf(E.g, E.pat, E.s, E.t, E.n))
        return true
    end
    local Snap, Why2 = snapshot(F)
    if not Snap then
        if Force then
            log("FLIP " .. Why .. " forced without selection snapshot (" .. Why2 .. "): selection will change")
        else
            -- rate-limited: a stuck selection would otherwise log 50 lines a second
            if Why2 ~= S.LastDefer or S.Tick - (S.LastDeferTick or 0) >= 250 then
                log("FLIP DEFER " .. Why2)
                S.LastDefer, S.LastDeferTick = Why2, S.Tick
            end
            return false
        end
    end

    local Obs0 = observe(true)
    local C0 = os.clock()
    local R = {}   -- results filled in by the protected body
    local BodyOk, BodyErr = pcall(function()
        local Ok, Err = c("selectEvents", App, F.Pattern, F.Group, Sound, Set)
        R.SelectOk = str(Ok) .. (Ok and "" or " " .. str(Err))
        local F2 = focus()
        R.NSel = cv("numSelectedInPattern", App)
        if type(R.NSel) == "number" and R.NSel > 0 then R.Before = readSelProb(F2) end   -- NI reads only with a selection
        R.FocusNote = ""
        if F2.SoundIndex ~= F.SoundIndex then R.FocusNote = " focusMovedTo=" .. str(F2.SoundIndex) end

        -- If the readers only see the focused sound, move focus to the event's sound (logged as a finding).
        if (R.NSel ~= 1 or type(R.Before) ~= "number" or R.Before < 0) and F2.SoundIndex ~= E.s then
            local OkF = c("setFocusSound", App, F2.Group, Sound, false)
            c("selectEvents", App, F2.Pattern, F2.Group, Sound, Set)
            R.NSel = cv("numSelectedInPattern", App)
            R.Before = (type(R.NSel) == "number" and R.NSel > 0) and readSelProb(F2) or nil
            R.FocusNote = R.FocusNote .. " neededFocusSwitch(ok=" .. str(OkF) .. ")"
        end

        R.After, R.Iters = R.Before, 0
        if Ok and R.NSel == 1 and type(R.Before) == "number" and R.Before >= 0 then
            local Delta = Want - R.Before
            if Delta ~= 0 then
                c("modifySelProb", App, Delta)
                R.After = readSelProb(F2)
                -- GUESS: Delta is in percent. If not, step by 1 and count calls.
                while type(R.After) == "number" and R.After ~= Want and R.Iters < 110 do
                    R.Iters = R.Iters + 1
                    local Prev = R.After
                    c("modifySelProb", App, Want > R.After and 1 or -1)
                    R.After = readSelProb(F2)
                    if R.After == Prev then break end
                end
            end
        end
    end)
    local C1 = os.clock()
    local Restored = false
    if Snap then
        local OkR, ResR = pcall(restore, Snap)
        Restored = OkR and ResR
        if not OkR then log("RESTORE error " .. str(ResR)) end
    end
    local C2 = os.clock()
    local Obs1 = observe(true)

    S.FlipCount = S.FlipCount + 1
    if not BodyOk then log("FLIP ERROR " .. str(BodyErr)) end
    log(string.format("FLIP #%d %s %s pass=%s want=%s before=%s after=%s iters=%s nsel=%s selectOk=%s%s process_cpu_flip=%.4f process_cpu_restore=%.4f restored=%s",
        S.FlipCount, Why, keyOf(E.g, E.pat, E.s, E.t, E.n), str(S.Pass), str(Want), str(R.Before), str(R.After),
        str(R.Iters), str(R.NSel), str(R.SelectOk), R.FocusNote or "", C1 - C0, C2 - C1, str(Restored)))
    log("FLIP-Q3 before " .. obsString(Obs0))
    log("FLIP-Q3 after  " .. obsString(Obs1))

    -- applied records what the event is known to hold now (nil = unknown, which shutdown treats as suspect)
    -- only trust a read taken with exactly this one event selected
    if R.NSel == 1 and type(R.After) == "number" then E.applied = R.After else E.applied = nil end
    E.suspect = (R.After ~= Want)
    if (not BodyOk or (Snap and not Restored)) and not S.Q2Off and not Force then
        S.Q2Off = true
        S.Queue = {}
        log("Q2 FLIPS LATCHED OFF after " .. (BodyOk and "RESTORE MISMATCH" or "flip error") ..
            "; kill switch can still put probabilities back")
    end
    return true
end

local function queueFlip(E, Want, Why)
    if E.applied == Want then return end
    S.Queue[#S.Queue + 1] = { E = E, Want = Want, Why = Why }
end

local function runQueue(Max)
    local Done = 0
    while #S.Queue > 0 and Done < Max do
        local Item = table.remove(S.Queue, 1)
        if Item.E.applied ~= Item.Want then
            local Handled = flip(Item.E, Item.Want, Item.Why)
            if not Handled then
                -- deferred: keep it, try again next tick
                table.insert(S.Queue, 1, Item)
                return
            end
            Done = Done + 1
        end
    end
end

------------------------------------------------------------------------------------------------------------------------
-- Pass logic
------------------------------------------------------------------------------------------------------------------------

local function entriesFor(PatternKey)
    local L = {}
    if type(PatternKey) ~= "string" or not tagged(PatternKey:match("^g[^|]*|(.*)$")) then return L end
    for _, E in pairs(S.Entries) do
        if ("g" .. str(E.g) .. "|" .. str(E.pat)) == PatternKey then L[#L + 1] = E end
    end
    table.sort(L, function(X, Y) if X.t ~= Y.t then return X.t < Y.t end return X.s < Y.s end)
    return L
end

-- Evaluates E for pass TargetPass and queues the matching flip.
local function evaluate(E, TargetPass, Why)
    local R, UpdatesPre = evalCond(E.cond, TargetPass, S.Pre[E.s])
    if UpdatesPre then S.Pre[E.s] = R end
    local Want = R and E.userProb or 0
    log(string.format("EVAL %s cond=%s forPass=%s result=%s want=%s applied=%s",
        keyOf(E.g, E.pat, E.s, E.t, E.n), E.cond, str(TargetPass), str(R), str(Want), str(E.applied)))
    queueFlip(E, Want, Why)
end

local function arm(PatternKey, Why)
    S.Pre = {}
    -- keep pending "off" restores: their entries are already deleted, so nothing else would put them back
    local Keep = {}
    for _, I in ipairs(S.Queue) do if I.Why == "off" then Keep[#Keep + 1] = I end end
    S.Queue = Keep
    local L = entriesFor(PatternKey)
    if #L == 0 and S.UntagLogged ~= PatternKey then
        S.UntagLogged = PatternKey
        log("ARM nothing to do for " .. str(PatternKey) .. " (untagged pattern or no conditions)")
        return
    end
    if #L == 0 then return end
    log("ARM pass 1 for " .. str(PatternKey) .. " (" .. #L .. " entries) " .. Why)
    for _, E in ipairs(L) do evaluate(E, 1, "arm") end
end

-- Events in (From, To] were just played in pass Pass: evaluate them for pass Pass + 1.
local function crossed(PatternKey, From, To, Pass)
    for _, E in ipairs(entriesFor(PatternKey)) do
        if E.t > From and E.t <= To then evaluate(E, Pass + 1, "cross") end
    end
end

local function transportTick()
    local F = focus()
    local Playing = isPlaying()
    local Pos = cv("calcPatternPosition", App)
    local Len = cv("getFocusPatternLength", App)

    if F.PatternKey ~= S.PatternKey then
        log(string.format("PATTERN focus %s -> %s playing=%s pos=%s begin=%s end=%s len=%s",
            str(S.PatternKey), str(F.PatternKey), str(Playing), str(Pos), str(F.Begin), str(F.End), str(Len)))
        S.PatternKey = F.PatternKey
        S.Pass = 1
        S.LastPos = Pos
        arm(F.PatternKey, "pattern switch")
    end

    if Playing and not S.Playing then
        S.Playing = true
        S.Pass = 1
        -- events exactly at the start count as crossed on the first tick
        S.LastPos = (type(F.Begin) == "number" and F.Begin or 0) - 1
        local TI = mv(App, "getTransportInfo")
        log(string.format("PLAY start pos=%s songTicks=%s begin=%s end=%s len=%s",
            str(Pos), str(mv(TI, "getPositionAsTicks")), str(F.Begin), str(F.End), str(Len)))
    elseif not Playing and S.Playing then
        S.Playing = false
        log("STOP pos=" .. str(Pos) .. " pass=" .. str(S.Pass))
        S.NeedsArm = true
    end

    if not Playing then
        if S.NeedsArm and F.PatternKey then
            S.NeedsArm = false
            arm(F.PatternKey, "stopped")
        end
        return
    end

    if type(Pos) ~= "number" or Pos >= 2147483648 or (A.NPOS ~= nil and Pos == A.NPOS) then
        if S.Tick % 50 == 0 then log("POS calcPatternPosition returned " .. str(Pos) .. " (skipped)") end
        return
    end

    if S.Tick % 25 == 0 then
        local TI = mv(App, "getTransportInfo")
        local SC = mv(App, "getStateCache")
        log(string.format("POS pos=%s songTicks=%s stepEditor=%s begin=%s end=%s len=%s pass=%s",
            str(Pos), str(mv(TI, "getPositionAsTicks")), str(mv(SC, "playPositionStepEditor")),
            str(F.Begin), str(F.End), str(Len), str(S.Pass)))
    end

    local Last = S.LastPos or Pos
    if Pos < Last then
        local End = type(F.End) == "number" and F.End or Last
        crossed(F.PatternKey, Last, End, S.Pass)
        S.Pass = S.Pass + 1
        log(string.format("WRAP pass=%s last=%s pos=%s len=%s", str(S.Pass), str(Last), str(Pos), str(Len)))
        crossed(F.PatternKey, (type(F.Begin) == "number" and F.Begin or 0) - 1, Pos, S.Pass)
    elseif Pos > Last then
        crossed(F.PatternKey, Last, Pos, S.Pass)
    end
    S.LastPos = Pos
end

------------------------------------------------------------------------------------------------------------------------
-- Q1: CONDITION control on Events page 2
------------------------------------------------------------------------------------------------------------------------

local COND_ENCODER = 6   -- logical encoder slot (5 is PROBABILITY); shown in widget 2 on page 2

local function conditionDisplay()
    local F = focus()
    if not F.Tagged then return "untag" end
    local Sel = selectedCached(F)
    if #Sel == 0 then return "-" end
    local Shown
    for _, Ev in ipairs(Sel) do
        local E = S.Entries[keyOf(F.GroupIndex or -1, F.PatternName, F.SoundIndex or -1, Ev.t, Ev.n)]
        local Cond = E and E.cond or "OFF"
        if Shown == nil then Shown = Cond elseif Shown ~= Cond then return "*" end
    end
    return Shown
end

local function conditionChange(Delta)
    local F = focus()
    local Sel = selectedInFocus(F)
    local Total = cv("numSelectedInPattern", App)
    log("UI turn delta=" .. str(Delta) .. " selectedFocused=" .. #Sel .. " selectedTotal=" .. str(Total) ..
        " pattern=" .. str(F.PatternKey) .. " sound=" .. str(F.SoundIndex))
    if not F.Tagged then
        log("UI ignored: pattern name " .. str(F.PatternName) .. " does not start with " .. TAG)
        return
    end
    if #Sel == 0 or not F.GroupIndex or F.SoundIndex == nil then return end

    -- cross-check the enumeration with NI's single-event readers
    if #Sel == 1 then
        log("UI check single: enumerated t=" .. str(Sel[1].t) .. " n=" .. str(Sel[1].n) ..
            " getSelectedNoteEventPosition=" .. str(cv("getSelPos", F.Song, F.Group, false)) ..
            " getSelectedNoteEventsPitch=" .. str(cv("getSelPitch", F.Song, F.Group, false)))
    end

    local First = S.Entries[keyOf(F.GroupIndex, F.PatternName, F.SoundIndex, Sel[1].t, Sel[1].n)]
    local Idx = CondIndex[First and First.cond or "OFF"] or 1
    Idx = math.max(1, math.min(#CONDS, Idx + (Delta > 0 and 1 or -1)))
    local NewCond = CONDS[Idx]

    local Prob = readSelProb(F)
    local ProbKnown = type(Prob) == "number" and Prob >= 0 and Prob <= 100
    if not ProbKnown and NewCond ~= "OFF" then
        for _, Ev in ipairs(Sel) do
            if not S.Entries[keyOf(F.GroupIndex, F.PatternName, F.SoundIndex, Ev.t, Ev.n)] then
                log("UI refused: probability read " .. str(Prob) .. " (mixed or unknown) for a new entry; select events with equal probability")
                return
            end
        end
    end
    for _, Ev in ipairs(Sel) do
        local K = keyOf(F.GroupIndex, F.PatternName, F.SoundIndex, Ev.t, Ev.n)
        local E = S.Entries[K]
        if NewCond == "OFF" then
            if E and S.Q2Off and E.applied ~= E.userProb then
                log("UI OFF kept " .. K .. ": Q2 flips are latched off, so its probability cannot be put back now (use the kill switch)")
            elseif E then
                S.Entries[K] = nil
                if E.applied ~= nil and E.applied ~= E.userProb then queueFlip(E, E.userProb, "off") end
            end
        elseif E then
            E.cond = NewCond
        else
            S.Entries[K] = { g = F.GroupIndex, pat = F.PatternName, s = F.SoundIndex, t = Ev.t, n = Ev.n,
                             cond = NewCond, userProb = Prob, applied = Prob }
        end
    end
    log("UI set " .. NewCond .. " on " .. #Sel .. " events (userProb read " .. str(Prob) .. ")")
    S.Dirty = true
    S.SelCacheTick = -1
    if not S.Playing then S.NeedsArm = true end
end

local function uiFail(Where, Err)
    S.UiOk = false
    log("UI ERROR in " .. Where .. ": " .. str(Err) .. " -> UI hooks latched off, native page continues")
    flush()
end

local function installPageHooks()
    local P = rawget(_G, "EventsPageMK3")
    if type(P) ~= "table" then
        log("UI EventsPageMK3 class not found (" .. type(P) .. "); no UI hooks")
        S.UiOk = false
        return
    end
    local OrigSetup = P.setupCustomEncoders
    local OrigUpdate = P.updateParameters
    local OrigEncoder = P.onScreenEncoder
    if type(OrigSetup) ~= "function" or type(OrigUpdate) ~= "function" or type(OrigEncoder) ~= "function" then
        log("UI expected methods missing; no UI hooks")
        S.UiOk = false
        return
    end

    P.setupCustomEncoders = function(self, ...)
        local R = table.pack(OrigSetup(self, ...))
        if S.Active and S.UiOk then
            local Ok, Err = pcall(function()
                if self.Encoders and self.Screen and self.Screen.ParameterWidgets then
                    self.Encoders:addEncoder(COND_ENCODER, "CONDITION", self.Screen.ParameterWidgets[2], 0.1,
                        function()
                            local Ok2, V = pcall(conditionDisplay)
                            if not Ok2 then uiFail("display", V) return "-" end
                            return V
                        end,
                        function(Delta)
                            local Ok2, Err2 = pcall(conditionChange, Delta)
                            if not Ok2 then uiFail("change", Err2) end
                        end,
                        function() return not (S.Active and S.UiOk) end)
                    log("UI CONDITION encoder added")
                end
            end)
            if not Ok then uiFail("setupCustomEncoders", Err) end
        end
        return table.unpack(R, 1, R.n)
    end

    P.updateParameters = function(self, ...)
        local R = table.pack(OrigUpdate(self, ...))
        if S.Active and S.UiOk then
            local Ok, Err = pcall(function()
                if self.ParameterHandler and self.ParameterHandler.PageIndex == 2
                   and self.Encoders and self.Encoders.CustomEncoders[COND_ENCODER] then
                    self.Encoders:updateEncoder(COND_ENCODER)
                end
            end)
            if not Ok then uiFail("updateParameters", Err) end
        end
        return table.unpack(R, 1, R.n)
    end

    P.onScreenEncoder = function(self, Idx, Inc, ...)
        if S.Active and S.UiOk and Idx == 2 then
            local Handled = false
            local Ok, Err = pcall(function()
                if self.ParameterHandler and self.ParameterHandler.PageIndex == 2
                   and self.Encoders and self.Encoders.CustomEncoders[COND_ENCODER]
                   and cv("getFocusEventPattern", App) ~= nil then
                    self.Encoders:onEncoderChanged(COND_ENCODER, Inc)
                    Handled = true
                end
            end)
            if not Ok then uiFail("onScreenEncoder", Err) end
            if Handled then return end
        end
        return OrigEncoder(self, Idx, Inc, ...)
    end

    log("UI hooks installed on EventsPageMK3 (setupCustomEncoders, updateParameters, onScreenEncoder)")
end

------------------------------------------------------------------------------------------------------------------------
-- One-off probes logged at start
------------------------------------------------------------------------------------------------------------------------

local function startupProbes()
    local F = focus()
    log("PROBE focus group=" .. str(F.GroupIndex) .. " pattern=" .. str(F.Pattern) .. " name=" .. str(F.PatternName) ..
        " sound=" .. str(F.SoundIndex) .. " begin=" .. str(F.Begin) .. " end=" .. str(F.End) ..
        " len=" .. str(cv("getFocusPatternLength", App)) .. " invalidTick=" .. str(cv("invalidTick")))
    if F.Pattern then
        local SP = mv(F.Pattern, "getStartParameter")
        local LP = mv(F.Pattern, "getLengthParameter")
        log("PROBE pattern start=" .. str(SP and mv(SP, "getValue")) .. " length=" .. str(LP and mv(LP, "getValue")))
        local BankP = F.Group and mv(F.Group, "getFocusPatternBankIndexParameter")
        log("PROBE focus pattern bank=" .. str(BankP and mv(BankP, "getValue")))
    end
    local Sound = cv("getFocusSound", App)
    local LockP = Sound and mv(Sound, "getProbabilityLockedParameter")
    log("PROBE PROB LOCK on focused sound=" .. str(LockP and mv(LockP, "getValue")))
    log("PROBE EventSet ctor type=" .. type(resolve("NI.DATA.EventSet")))
    log("Q3 start " .. obsString(observe(true)))
end

------------------------------------------------------------------------------------------------------------------------
-- Kill switch at run time
------------------------------------------------------------------------------------------------------------------------

local function shutdown(Why)
    log("KILL " .. Why .. ": restoring user probabilities, then inert")
    local Left = {}
    -- pending "off" restores belong to entries already removed from S.Entries: do them first
    local Pending = S.Queue
    S.Queue = {}
    for _, I in ipairs(Pending) do
        if I.Why == "off" and I.E.applied ~= I.Want then
            local Ok, Err = pcall(flip, I.E, I.Want, "kill-off", true)
            if not Ok then log("KILL off-restore error " .. str(Err)) end
            if not Ok or I.E.applied ~= I.Want then
                Left[#Left + 1] = keyOf(I.E.g, I.E.pat, I.E.s, I.E.t, I.E.n)
            end
        end
    end
    for K, E in pairs(S.Entries) do
        if E.applied ~= E.userProb or E.suspect then
            local Ok, Err = pcall(flip, E, E.userProb, "kill", true)
            if not Ok then log("KILL restore error " .. str(Err)) end
            if not Ok or E.applied ~= E.userProb then Left[#Left + 1] = K end
        end
    end
    if S.Dirty then pcall(writeSidecar) end
    S.Active = false
    S.UiOk = false
    if #Left > 0 then
        log("KILL left " .. #Left .. " events NOT at their stored probability (check page 2 by hand): " .. table.concat(Left, " "))
    end
    log("KILL done, " .. #Left .. " left flipped")
    flush()
end

------------------------------------------------------------------------------------------------------------------------
-- Timer
------------------------------------------------------------------------------------------------------------------------

local function onTick()
    S.Tick = S.Tick + 1

    if not S.Started then
        S.Started = true
        log("=== TrigCondSpike start ===")
        resolveApi()
        loadSidecar()
        local Ok, Err = pcall(installPageHooks)
        if not Ok then uiFail("installPageHooks", Err) end
        local Ok2, Err2 = pcall(startupProbes)
        if not Ok2 then log("PROBE error " .. str(Err2)) end
        flush()
    end

    -- timer rate: ticks per wall-clock second, logged every 10 s
    local Now = os.time()
    if S.RateSec == nil then S.RateSec = Now end
    S.RateTicks = S.RateTicks + 1
    if Now - S.RateSec >= 10 then
        log(string.format("TIMER %.1f ticks/s over %d s", S.RateTicks / (Now - S.RateSec), Now - S.RateSec))
        S.RateSec, S.RateTicks = Now, 0
    end

    if S.Tick % 100 == 0 and fileExists(OFF_PATH) then
        shutdown("off file appeared")
        return
    end

    transportTick()
    runQueue(2)

    if S.Tick % 10 == 0 then pollObserve() end
    if S.Dirty and S.Tick - S.LastWrite >= 50 then writeSidecar() end
    if S.Tick % 50 == 0 then flush() end
end

local OrigTimer = MaschineControllerMH1071.onControllerTimer

function MaschineControllerMH1071:onControllerTimer(...)
    local R = table.pack(OrigTimer(self, ...))
    if S.Active then
        local Ok, Err = pcall(onTick)
        if not Ok then
            S.Active = false
            S.UiOk = false
            log("TIMER ERROR " .. str(Err) .. " -> spike latched off (event probabilities may be left flipped; see README)")
            flush()
        end
    end
    return table.unpack(R, 1, R.n)
end

log("=== TrigCondSpike loaded (hooks wait for first timer tick) ===")
flush()
return true
