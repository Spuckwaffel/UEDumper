local speed = 0.5

local world = GetWorld()
if not world then
	print("No world is loaded")
	return
end

local settings = world.PersistentLevel.WorldSettings
if not settings then
	print("The level has no world settings")
	return
end

print("Time dilation was", settings.TimeDilation)
settings.TimeDilation = speed
print("Time dilation is now", settings.TimeDilation)
