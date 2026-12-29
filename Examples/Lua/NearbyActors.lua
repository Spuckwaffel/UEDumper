local maximumDistance = 5000.0

---@param actor AActor
---@param target AActor
---@return number
local function DistanceBetween(actor, target)
	local from = actor.RootComponent.RelativeLocation
	local to = target.RootComponent.RelativeLocation

	local x = from.X - to.X
	local y = from.Y - to.Y
	local z = from.Z - to.Z

	return math.sqrt(x * x + y * y + z * z)
end

local world = GetWorld()
if not world or #world.OwningGameInstance.LocalPlayers == 0 then
	print("No local player")
	return
end

local controller = world.OwningGameInstance.LocalPlayers[1].PlayerController
if not controller then
	print("The local player has no controller")
	return
end

local pawn = controller.AcknowledgedPawn
if not pawn or not pawn.RootComponent then
	print("The local player has no pawn")
	return
end

for index, actor in ipairs(world.PersistentLevel.Actors) do
	if actor and actor:IsA("APawn") and actor.RootComponent then
		local distance = DistanceBetween(actor, pawn)

		if distance > 0.0 and distance < maximumDistance then
			print(actor:GetName(), math.floor(distance / 100.0) .. " m")
		end
	end
end
