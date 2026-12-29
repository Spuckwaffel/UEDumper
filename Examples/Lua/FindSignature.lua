local signature = "48 8B 1D ? ? ? ? 48 85 DB 74"
local displacementOffset = 3
local instructionSize = 7

local matches = Process.FindPattern(signature)
print(#matches .. " matches for " .. signature)

for index, match in ipairs(matches) do
	if index > 20 then
		print("...")
		break
	end

	local target = match + instructionSize + Process.ReadI32(match + displacementOffset)

	print("code +" .. Hex(match - Process.Base()), "global +" .. Hex(target - Process.Base()), "holds " .. Hex(Process.ReadU64(target)))
end
