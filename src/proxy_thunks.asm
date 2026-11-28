; Every d3d11.dll export the mod does not wrap in proxy.cpp jumps to the same export of the system's d3d11.dll, so a
; component that finds this DLL by name gets working entry points. A thunk does not know its export's signature: it
; passes all registers and the caller's stack through unchanged, and the target returns straight to the caller.
; The first call asks cotw_resolve_thunk for the target and caches it; later calls jump through the cache.

extern cotw_resolve_thunk : proc

THUNK macro name
  .const
name&_name db "&name", 0

  .data
  align 8
name&_target dq 0

  .code
cotw_thunk_&name proc
  mov rax, name&_target
  test rax, rax
  jz name&_resolve
  jmp rax
cotw_thunk_&name endp

; Entered with the caller's stack, as if called. 88h keeps rsp 16-byte aligned for the call and the xmm stores.
name&_resolve proc private frame
  sub rsp, 88h
  .allocstack 88h
  .endprolog
  movdqa [rsp+20h], xmm0
  movdqa [rsp+30h], xmm1
  movdqa [rsp+40h], xmm2
  movdqa [rsp+50h], xmm3
  mov [rsp+60h], rcx
  mov [rsp+68h], rdx
  mov [rsp+70h], r8
  mov [rsp+78h], r9
  lea rcx, name&_name
  call cotw_resolve_thunk
  ; Threads that resolve at the same time all store the same pointer.
  mov name&_target, rax
  movdqa xmm0, [rsp+20h]
  movdqa xmm1, [rsp+30h]
  movdqa xmm2, [rsp+40h]
  movdqa xmm3, [rsp+50h]
  mov rcx, [rsp+60h]
  mov rdx, [rsp+68h]
  mov r8, [rsp+70h]
  mov r9, [rsp+78h]
  add rsp, 88h
  ; The unwinder recognizes add rsp + a rip-relative indirect jmp as an epilog.
  jmp qword ptr name&_target
name&_resolve endp
endm

THUNK CreateDirect3D11DeviceFromDXGIDevice
THUNK CreateDirect3D11SurfaceFromDXGISurface
THUNK D3D11CoreCreateDevice
THUNK D3D11CoreCreateLayeredDevice
THUNK D3D11CoreGetLayeredDeviceSize
THUNK D3D11CoreRegisterLayers
THUNK D3D11CreateDeviceForD3D12
THUNK D3D11On12CreateDevice
THUNK D3DKMTCloseAdapter
THUNK D3DKMTCreateAllocation
THUNK D3DKMTCreateContext
THUNK D3DKMTCreateDevice
THUNK D3DKMTCreateSynchronizationObject
THUNK D3DKMTDestroyAllocation
THUNK D3DKMTDestroyContext
THUNK D3DKMTDestroyDevice
THUNK D3DKMTDestroySynchronizationObject
THUNK D3DKMTEscape
THUNK D3DKMTGetContextSchedulingPriority
THUNK D3DKMTGetDeviceState
THUNK D3DKMTGetDisplayModeList
THUNK D3DKMTGetMultisampleMethodList
THUNK D3DKMTGetRuntimeData
THUNK D3DKMTGetSharedPrimaryHandle
THUNK D3DKMTLock
THUNK D3DKMTOpenAdapterFromHdc
THUNK D3DKMTOpenResource
THUNK D3DKMTPresent
THUNK D3DKMTQueryAdapterInfo
THUNK D3DKMTQueryAllocationResidency
THUNK D3DKMTQueryResourceInfo
THUNK D3DKMTRender
THUNK D3DKMTSetAllocationPriority
THUNK D3DKMTSetContextSchedulingPriority
THUNK D3DKMTSetDisplayMode
THUNK D3DKMTSetDisplayPrivateDriverFormat
THUNK D3DKMTSetGammaRamp
THUNK D3DKMTSetVidPnSourceOwner
THUNK D3DKMTSignalSynchronizationObject
THUNK D3DKMTUnlock
THUNK D3DKMTWaitForSynchronizationObject
THUNK D3DKMTWaitForVerticalBlankEvent
THUNK D3DPerformance_BeginEvent
THUNK D3DPerformance_EndEvent
THUNK D3DPerformance_GetStatus
THUNK D3DPerformance_SetMarker
THUNK EnableFeatureLevelUpgrade
THUNK OpenAdapter10
THUNK OpenAdapter10_2

end
