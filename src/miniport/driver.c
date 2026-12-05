// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: driver entry and unload.
 */

#include "miniport.h"

DRIVER_INITIALIZE DriverEntry;
static MINIPORT_UNLOAD AqUnload;

NDIS_HANDLE AqDriverHandle;

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
	NDIS_MINIPORT_DRIVER_CHARACTERISTICS chars;

	NdisZeroMemory(&chars, sizeof(chars));
	chars.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
	chars.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_3;
	chars.Header.Size = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_3;

	chars.MajorNdisVersion = NDIS_MINIPORT_MAJOR_VERSION;
	chars.MinorNdisVersion = NDIS_MINIPORT_MINOR_VERSION;
	chars.MajorDriverVersion = AQ_DRIVER_VERSION_MAJOR;
	chars.MinorDriverVersion = AQ_DRIVER_VERSION_MINOR;

	chars.InitializeHandlerEx = AqInitializeEx;
	chars.HaltHandlerEx = AqHaltEx;
	chars.UnloadHandler = AqUnload;
	chars.PauseHandler = AqPause;
	chars.RestartHandler = AqRestart;
	chars.OidRequestHandler = AqOidRequest;
	chars.SendNetBufferListsHandler = AqSendNetBufferLists;
	chars.ReturnNetBufferListsHandler = AqReturnNetBufferLists;
	chars.CancelSendHandler = AqCancelSend;
	chars.CheckForHangHandlerEx = AqCheckForHangEx;
	chars.ResetHandlerEx = AqResetEx;
	chars.DevicePnPEventNotifyHandler = AqDevicePnPEventNotify;
	chars.ShutdownHandlerEx = AqShutdownEx;
	chars.CancelOidRequestHandler = AqCancelOidRequest;

	return NdisMRegisterMiniportDriver(DriverObject, RegistryPath, NULL,
					   &chars, &AqDriverHandle);
}

static VOID AqUnload(PDRIVER_OBJECT DriverObject)
{
	UNREFERENCED_PARAMETER(DriverObject);

	NdisMDeregisterMiniportDriver(AqDriverHandle);
}
