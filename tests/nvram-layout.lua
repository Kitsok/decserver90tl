-- Dump the layout from guest RAM after MNENG3 initializes it.
local memory = manager.machine.devices[":maincpu"].spaces["program"]
for id = 0, 59 do
    local entry = 0x079ac16c + id * 16
    print(string.format("ROW %2d %04x %04x %08x %08x %04x %04x", id,
        memory:read_u16(entry), memory:read_u16(entry + 2),
        memory:read_u32(entry + 4), memory:read_u32(entry + 8),
        memory:read_u16(entry + 12), memory:read_u16(entry + 14)))
end
print(string.format("IDENTITY %04x%04x%04x",
    memory:read_u16(0x200000), memory:read_u16(0x200002), memory:read_u16(0x200004)))
