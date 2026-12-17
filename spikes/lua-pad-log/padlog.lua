-- BEGIN THROWAWAY TEST: logs pad messages. (A knob test using setFloatParameterNoUndo crashed Maschine and was removed.)
do
    local Folder = "/run/media/mmcblk0p1/PadProbe/"
    local Log = io.open(Folder .. "lua-pads.csv", "w")
    local Ticks, Lines = 0, 0

    local function write(...)
        if not Log or Lines > 50000 then return end
        Lines = Lines + 1
        local Parts = { os.time(), Ticks }
        for _, V in ipairs({...}) do Parts[#Parts + 1] = tostring(V) end
        Log:write(table.concat(Parts, ","), "\n")
    end

    local PadEvent = MaschineControllerMH1071.onPadEvent
    function MaschineControllerMH1071:onPadEvent(PadIndex, Trigger, PadValue)
        pcall(write, "pad", PadIndex, tostring(Trigger), tostring(PadValue))
        return PadEvent(self, PadIndex, Trigger, PadValue)
    end

    local ControllerTimer = MaschineControllerMH1071.onControllerTimer
    function MaschineControllerMH1071:onControllerTimer()
        Ticks = Ticks + 1
        if Ticks % 20 == 0 then
            if Log then Log:flush() end
        end
        return ControllerTimer(self)
    end
    write("loaded")
end
-- END THROWAWAY TEST

