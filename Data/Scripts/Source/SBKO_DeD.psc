Scriptname SBKO_DeD Hidden
{SimpleBleedoutKO 2.2.2 - the bridge to DeD Defeat (Delectatio et Dominium's DeDService).
 Called by SimpleBleedoutKO.dll ONLY while DeD_Framework.esp is loaded, so SBKO without DeD never touches DeDService.
 SBKO stands aside for anyone DeD Defeat holds down; after a load, or when DeD sent its "recovered" with no person attached
 (she was not in memory), the DLL asks here whether DeD still holds her.}

; 1.0 = DeD still holds her (downed, or standing but pacified while she recovers), 0.0 = not DeD's, -1.0 = not found.
Float Function IsDowned(Int aiFormId) Global
	Actor akNpc = Game.GetFormEx(aiFormId) as Actor
	If akNpc == None
		Return -1.0
	EndIf
	If DeDService.IsDowned(akNpc)
		Return 1.0
	EndIf
	If DeDService.IsPacified(akNpc)
		Return 1.0
	EndIf
	Return 0.0
EndFunction
