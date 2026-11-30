"""Register the signed virtual sound card on a fresh Windows test machine."""
from ctypes import *
from ctypes.wintypes import *
from pathlib import Path
import subprocess
import time

device_api = WinDLL('setupapi', use_last_error=True)
newdev = WinDLL('newdev',use_last_error=True)
class GUID(Structure):
    _fields_=[('value',c_byte*16)]
class DEVICE(Structure):
    _fields_=[('cbSize',DWORD),('ClassGuid',GUID),('DevInst',DWORD),('Reserved',c_size_t)]
def call(function, result, types, *args):
    function.argtypes=types
    function.restype=result
    val=function(*args)
    if not val or val==c_void_p(-1).value: raise WinError(get_last_error())
    return val
inf=str(Path('vbMmeCable64_win10.inf').resolve())
guid=GUID()
name=create_unicode_buffer(64)
call(device_api.SetupDiGetINFClassW,BOOL,[LPCWSTR,POINTER(GUID),LPWSTR,DWORD,POINTER(DWORD)],inf,byref(guid),name,64,None)
devices=call(device_api.SetupDiCreateDeviceInfoList,HANDLE,[POINTER(GUID),HWND],byref(guid),None)
dev=DEVICE()
dev.cbSize=sizeof(DEVICE)
call(device_api.SetupDiCreateDeviceInfoW,BOOL,[HANDLE,LPCWSTR,POINTER(GUID),LPCWSTR,HWND,DWORD,POINTER(DEVICE)],devices,name,byref(guid),None,None,1,byref(dev))
hwid=create_unicode_buffer('VBAudioVACWDM\0')
call(device_api.SetupDiSetDeviceRegistryPropertyW,BOOL,[HANDLE,POINTER(DEVICE),DWORD,c_void_p,DWORD],devices,byref(dev),1,hwid,sizeof(hwid))
call(device_api.SetupDiCallClassInstaller,BOOL,[DWORD,HANDLE,POINTER(DEVICE)],0x19,devices,byref(dev))
reboot=BOOL()
call(newdev.UpdateDriverForPlugAndPlayDevicesW,BOOL,[HWND,LPCWSTR,LPCWSTR,DWORD,POINTER(BOOL)],None,'VBAudioVACWDM',inf,5,byref(reboot))
for _ in range(20):
    check=subprocess.run(['powershell','-NoProfile','-Command',"(Get-PnpDevice -Class AudioEndpoint -PresentOnly).FriendlyName"],capture_output=True,text=True)
    if windll.winmm.waveOutGetNumDevs() > 0:
        print(check.stdout,flush=True)
        print('Virtual playback endpoint ready.')
        break
    time.sleep(1)
else:
    print(f'Playback endpoint query was inconclusive, reboot requested={reboot.value}. {check.stdout}',flush=True)
