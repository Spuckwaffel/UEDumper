local function DecryptField(value, key)
	if value == 0 then
		return 0
	end

	return Bits.Rol64(value, 23) ~ key
end

Decrypt["AActor.RootComponent"] = function(value, address)
	return DecryptField(value, 0x6C0193A7D2)
end

Decrypt["APlayerState.PawnPrivate"] = function(value, address)
	return DecryptField(value, 0x35E48B1F06)
end

Decrypt["AGameStateBase.PlayerArray"] = function(value, address)
	return DecryptField(value, 0x7741CC925A)
end

Decrypt["AGameStateBase.PlayerArray_Num"] = function(value, address)
	return (value ~ 0x2F1B) & 0xFFFFFFFF
end

Decrypt["USceneComponent.RelativeLocation"] = function(value, address)
	return value ~ Process.ReadU64(Process.Base() + 0x8BC4E00)
end
