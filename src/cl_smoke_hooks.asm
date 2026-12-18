; Optional volumetric smoke: register-preserving stubs for the hook sites in cl_smoke.c.
; Each stub saves the integer registers, flags and the x87/SSE state around the C callback,
; so the engine code it interrupts sees exactly what it would have seen without it.

; Save everything; afterwards [ebp] = EDI, [ebp+4] = ESI, [ebp+8] = EBP, [ebp+16] = EBX,
; [ebp+20] = EDX, [ebp+24] = ECX, [ebp+28] = EAX, [ebp+32] = EFLAGS, [ebp+36] = return address.
%macro SMOKE_SAVE 0
	pushfd
	pushad
	mov ebp, esp
	sub esp, 512
	and esp, -16
	fxsave [esp]
%endmacro

%macro SMOKE_RESTORE 0
	fxrstor [esp]
	mov esp, ebp
	popad
	popfd
%endmacro

SECTION .rodata
	oRB_Emissive         dd 0x64AEF0
	oRB_DrawScene        dd 0x64ACD0
	oFX_SpawnContinue    dd 0x4A1158
	oFloatZContinue      dd 0x5F9C24

SECTION .text

extern CL_Smoke_Composite
extern CL_Smoke_ParticlesBegin
extern CL_Smoke_FxSpawn
extern cl_smoke_sceneDepth

; call 0x64ACD0 at 0x64AD70 (3D scene drawn; ESI = GfxViewInfo*)
global CL_Smoke_Stub_Composite
CL_Smoke_Stub_Composite:
	call dword [oRB_DrawScene]
	SMOKE_SAVE
	push dword [ebp + 4]
	call CL_Smoke_Composite
	add esp, 4
	SMOKE_RESTORE
	ret

; call 0x64AEF0 at 0x64B372 (emissive pass; EDI = GfxViewInfo*)
global CL_Smoke_Stub_Particles
CL_Smoke_Stub_Particles:
	SMOKE_SAVE
	push dword [ebp]
	call CL_Smoke_ParticlesBegin
	add esp, 4
	SMOKE_RESTORE
	jmp dword [oRB_Emissive]

; jmp at 0x4A1150, the shared effect spawn (EAX = FxEffectDef*, stack: ?, time, origin).
; A nonzero callback result suppresses the stock effect and returns NULL to the caller.
global CL_Smoke_Stub_FxSpawn
CL_Smoke_Stub_FxSpawn:
	SMOKE_SAVE
	push dword [ebp + 48]
	push dword [ebp + 44]
	push dword [ebp + 28]
	call CL_Smoke_FxSpawn
	add esp, 12
	test eax, eax
	jnz .suppress
	SMOKE_RESTORE
	sub esp, 0x10                 ; the eight bytes the jump replaced
	push ebx
	mov ebx, [esp + 0x18]
	jmp dword [oFX_SpawnContinue]
.suppress:
	SMOKE_RESTORE
	xor eax, eax
	ret

; jmp at 0x5F9C1E: mov [ebx+0x13A8], dl sets GfxViewInfo.needsFloatZ
global CL_Smoke_Stub_SceneDepth
CL_Smoke_Stub_SceneDepth:
	pushfd
	cmp byte [cl_smoke_sceneDepth], 0
	je .original
	mov byte [ebx + 0x13A8], 1
	popfd
	jmp dword [oFloatZContinue]
.original:
	mov byte [ebx + 0x13A8], dl
	popfd
	jmp dword [oFloatZContinue]
