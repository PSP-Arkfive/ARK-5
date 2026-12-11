#include <string.h>
#include <pspsdk.h>
#include <pspsysmem_kernel.h>
#include <pspinit.h>
#include <pspdisplay_kernel.h>
#include <pspiofilemgr.h>
#include <pspsysevent.h>
#include <pspumd.h>

#include <systemctrl_ark.h>
#include <cfwmacros.h>

#include <systemctrl.h>
#include <systemctrl_se.h>

#include "high_mem.h"
#include "region_free.h"
#include "libertas.h"
#include "overclock.h"


extern u32 psp_model;
extern ARKConfig* ark_config;
extern SEConfigARK* se_config;

// Previous Module Start Handler
STMOD_HANDLER previous = NULL;
// Previous SystemBooted Handler
SYSBOOT_HANDLER sysboot_prev = NULL;

extern void usb_charge(u32 milis);
extern int sceKernelSuspendThreadPatched(SceUID thid);

static int _sceKernelBootFromForUmdMan(void)
{
    return 0x20;
}

void patch_sceUmdMan_driver(SceModule* mod)
{
    int apitype = sceKernelInitApitype();
    if (apitype == 0x152 || apitype == 0x141) {
        sctrlHookImportByNID(mod, "InitForKernel", 0x27932388, _sceKernelBootFromForUmdMan);
    }
}

//prevent umd-cache in homebrew, so we can drain the cache partition.
void patch_umdcache(SceModule* mod)
{
    int apitype = sceKernelInitApitype();
    if (apitype == 0x152 || apitype == 0x141){
        //kill module start
        u32 text_addr = mod->text_addr;
        u32 top_addr = text_addr + mod->text_size;
        for (u32 addr=text_addr; addr<top_addr; addr+=4){
            if (_lw(addr) == 0x34440D40){
                MAKE_DUMMY_FUNCTION_RETURN_1(addr+4);
                break;
            }
        }
    }
}

void patch_scePower_Service(SceModule* mod)
{
    // scePowerGetBacklightMaximum always returns 4
    u32 text_addr = mod->text_addr;
    u32 top_addr = text_addr + mod->text_size;
    for (u32 addr=text_addr; addr<top_addr; addr+=4){
        if (_lw(addr) == 0x0067280B){
            _sw(NOP, addr-16);
            break;
        }
    }
}

void patch_sceDisplay_Service(void)
{
    // int sceDve_driver_77832653(int level)
    // override level = 0 to enforce standard v-sync/h-sync timing in digital video encoder.
    u32 p1 = sctrlHENFindFunction("sceDisplay_Service", "sceDve_driver", 0x77832653);
    if (p1 && _lw(p1 + 0x10) == 0x00808021) {
        _sw(0x00008021, p1 + 0x10);
    }

    // int sceDve_driver_253B69B6(int word_a, int word_b, int word_c)
    // override word_b = 0 and word_c = 0 to zero extra VBI metadata words
    // but retain word_a to preserve WSS aspect ratio.
    u32 p2 = sctrlHENFindFunction("sceDisplay_Service", "sceDve_driver", 0x253B69B6);
    if (p2 && _lw(p2 + 0x1C) == 0x00A08821 && _lw(p2 + 0x2C) == 0x00C08021)
    {
        _sw(0x00008821, p2 + 0x1C);
        _sw(0x00008021, p2 + 0x2C);
    }
}

void patch_GameBoot(SceModule* mod){
    u32 p1 = 0;
    u32 p2 = 0;
    int patches = 2;
    for (u32 addr=mod->text_addr; addr<mod->text_addr+mod->text_size && patches; addr+=4){
        u32 data = _lw(addr);
        if (data == 0x2C43000D){
            p1 = addr-36;
            patches--;
        }
        else if (data == 0x27BDFF20 && _lw(addr-4) == 0x27BD0040){
            p2 = addr-24;
            patches--;
        }
    }
    _sw(JAL(p1), p2);
    _sw(0x24040002, p2 + 4);
}

void disable_PauseGame(SceModule* mod)
{
    static int pause_disabled = 0;
    if(psp_model == PSP_GO && !pause_disabled) {
        u32 text_addr = mod->text_addr;
        for(int i=0; i<2; i++) {
            _sw(NOP, text_addr + 0x00000574 + i * 4);
        }
        pause_disabled = 1;
    }
}

int sceUmdRegisterUMDCallBackPatched(int cbid) {
    int k1 = pspSdkSetK1(0);
    int res = sceKernelNotifyCallback(cbid, PSP_UMD_NOT_PRESENT);
    pspSdkSetK1(k1);
    return res;
}

static int sceGpioPortReadPatched(void) {
    int GPRValue = *((int *) 0xBE240004);
    GPRValue = GPRValue & 0xFBFFFFFF;
    return GPRValue;
}

// This patch injects Inferno with no ISO to simulate an empty UMD drive on homebrew
int (*_sctrlKernelLoadExecVSHWithApitypeNoUMD)(int apitype, const char * file, struct SceKernelLoadExecVSHParam * param) = NULL;
int sctrlKernelLoadExecVSHWithApitypeNoUMD(int apitype, const char * file, struct SceKernelLoadExecVSHParam * param)
{
    if (apitype < 0x123 && apitype > 0x126 && sctrlSEGetBootConfFileIndex() != MODE_INFERNO){ // homebrew API not using Inferno
        sctrlSESetBootConfFileIndex(MODE_INFERNO); // force inferno to simulate UMD drive
        sctrlSESetUmdFile(""); // empty UMD drive (makes sceUmdCheckMedium return false)
    }
    return _sctrlKernelLoadExecVSHWithApitypeNoUMD(apitype, file, param);
}

int (*_sceSysconCtrlLEDOrig)(int, int);
void disableLEDs(){
    if (se_config->noled){
        int (*_sceSysconCtrlLED)(int, int);
        _sceSysconCtrlLED = (void*)sctrlHENFindFunction("sceSYSCON_Driver", "sceSyscon_driver", 0x18BFBE65);
        for (int i=0; i<4; i++) _sceSysconCtrlLED(i, 0);
        static u32 dummy[2] = {JR_RA, LI_V0(0)};
        HIJACK_FUNCTION(_sceSysconCtrlLED, dummy, _sceSysconCtrlLEDOrig);
        sctrlFlushCache();
    }
}

void disableUMD(){
    if (se_config->noumd && psp_model != PSP_GO){
        // disable UMD drive by software, only do this if not running an ISO driver
        if (sceKernelFindModuleByName("PRO_Inferno_Driver")==NULL && sceKernelFindModuleByName("sceNp9660_driver")==NULL){
            // redirect UMD callback to DISC_NOT_PRESENT
            u32 f = sctrlHENFindFunction("sceUmd_driver", "sceUmdUser", 0xAEE7404D);
            if (f){
                REDIRECT_FUNCTION(f, sceUmdRegisterUMDCallBackPatched);
            }
            // remove umd driver
            sceIoDelDrv("umd");
            // force UMD check medium to always return 0 (no medium)
            u32 CheckMedium = sctrlHENFindFunction("sceUmd_driver", "sceUmdUser", 0x46EBB729);
            if (CheckMedium){
                MAKE_DUMMY_FUNCTION_RETURN_0(CheckMedium);
            }
        }
        // patch loadexec to use inferno for UMD drive emulation (needed for some homebrews to load)
        HIJACK_FUNCTION(K_EXTRACT_IMPORT(sctrlKernelLoadExecVSHWithApitype), sctrlKernelLoadExecVSHWithApitypeNoUMD, _sctrlKernelLoadExecVSHWithApitypeNoUMD);
        // patch GPIO to disable UMD drive electrically
        u32 sceGpioPortRead = sctrlHENFindFunction("sceLowIO_Driver", "sceGpio_driver", 0x4250D44A);
        REDIRECT_FUNCTION(sceGpioPortRead, sceGpioPortReadPatched);
    }
}

int (* _sceIoAddDrv)(PspIoDrv *drv);
int sceIoAddDrvHook(PspIoDrv *drv){
    if (strcmp(drv->name, "fatef")==0 || strcmp(drv->name, "fateh")==0){
    	return 0;
    }
    return _sceIoAddDrv(drv);
}

int (* _sceIoAssign)(const char *dev1, const char *dev2, const char *dev3, int mode, void* unk1, long unk2);
int sceIoAssignHook(const char *dev1, const char *dev2, const char *dev3, int mode, void* unk1, long unk2){
    if (strcmp(dev1, "ef0")==0 || strcmp(dev1, "eh0")==0 || strcmp(dev1, "fatef0")==0 || strcmp(dev1, "fateh0")==0 || strncmp(dev1, "eflash", 6)==0){
    	return 0;
    }
    return _sceIoAssign(dev1, dev2, dev3, mode, unk1, unk2);
}

void disableEf0(){
    if (se_config->deadef && psp_model == PSP_GO){
        // remove ef0 driver
        sceIoDelDrv("fatef");
        sceIoDelDrv("fateh");
        // patch driver functions
        u32 IoAddDrv = sctrlHENFindFunction("sceIOFileManager", "IoFileMgrForKernel", 0x8E982A74);
        u32 IoAssign = sctrlHENFindFunction("sceIOFileManager", "IoFileMgrForKernel", 0xB2A628C1);
        HIJACK_FUNCTION(IoAddDrv, sceIoAddDrvHook, _sceIoAddDrv);
        HIJACK_FUNCTION(IoAssign, sceIoAssignHook, _sceIoAssign);
    }
}

void processSettings(){

    // USB Charging
    if (se_config->usbcharge){
        usb_charge(5000000); // enable usb charging
    }

    // check launcher mode
    if (se_config->launcher_mode){
        strcpy(ark_config->launcher, VBOOT_PBP); // set CFW in launcher mode
    }
    else{
        ark_config->launcher[0] = 0; // disable launcher mode
    }

    // VSH region
    if (se_config->vshregion) patch_sceChkreg();

    // Disable LED
    disableLEDs();
}

int ARKPSPOnModuleStart(SceModule * mod){

    if (strcmp(mod->modname, "CWCHEATPRX") == 0) {
        if (sceKernelInitKeyConfig() == PSP_INIT_KEYCONFIG_POPS) {
        	sctrlHookImportByNID(mod, "ThreadManForKernel", 0x9944F31F, sceKernelSuspendThreadPatched);
        	goto flush;
        }
    }

    if (strcmp(mod->modname, "sceUmdMan_driver") == 0) {
        patch_sceUmdMan_driver(mod);
        patch_umd_idslookup(mod);
        goto flush;
    }

    if (strcmp(mod->modname, "sceUmdCache_driver") == 0) {
        patch_umdcache(mod);
        goto flush;
    }

    if (strcmp(mod->modname, "sceWlan_Driver") == 0) {
        patch_sceWlan_Driver(mod);
        patch_Libertas_MAC(mod);
        goto flush;
    }

    if (strcmp(mod->modname, "scePower_Service") == 0) {
        patch_scePower_Service(mod);
        goto flush;
    }

    if (strcmp(mod->modname, "sceDisplay_Service") == 0) {
        patch_sceDisplay_Service();
        goto flush;
    }

    if (strcmp(mod->modname, "sceMediaSync") == 0) {
        // Handle some settings
        processSettings();
        // Get the PLL ready for overclocking while the system is still booting
        prepareOverclock();
        goto flush;
    }

    if (strcmp(mod->modname, "sceImpose_Driver") == 0){
        // Handle Inferno cache setting
        if (psp_model>PSP_1000) { // 8M cache on other models
            se_config->iso_cache_size_kb = 64;
            se_config->iso_cache_num = 128;
            se_config->iso_cache_partition = 9;
        }
        // Disable Pause feature on PSP Go
        if (se_config->disable_pause){
            disable_PauseGame(mod);
        }
        // Disable UMD Drive
        disableUMD();
        disableEf0();
        goto flush;
    }

    if (strcmp(mod->modname, "sceLoadExec") == 0){
        prepatch_partitions();
        goto flush;
    }

    if (strcmp(mod->modname, "game_plugin_module") == 0) {
        if (se_config->skiplogos == 1 || se_config->skiplogos == 2) {
            patch_GameBoot(mod);
        }
        goto flush;
    }

    if (strcmp(mod->modname, "sceUSBCam_Driver") == 0 || strcmp(mod->modname, "sceUSBMic_Driver") == 0){
        extern int is_usb_charging;
        extern int usb_charge_break;
        if (is_usb_charging){
            usb_charge_break = 1;
            usb_charge(100);
            sceKernelDelayThread(2000);
        }
        goto flush;
    }

    if (strcmp(mod->modname, "sceNetApctl_Library") == 0) {
        if (se_config->wpa2){
            patchSceNetWpa2(mod);
        }
        goto flush;
    }

    if (strcmp(mod->modname, "vsh_module") == 0){
        if (se_config->umdregion){
            patch_vsh_region_check(mod);
        }
        goto flush;
    }

    if (strcmp(mod->modname, "Legacy_Software_Loader") == 0)
    {
        if (sceKernelInitApitype() == PSP_INIT_APITYPE_EF2)
        {
        	_sw( 0x10000005, mod->text_addr + 0x0000014C );
        	goto flush;
        }
    }

flush:
    sctrlFlushCache();

    // Forward to previous Handler
    if (previous) return previous(mod);
    return 0;
}

int (*_sctrlKernelLoadExecVSHWithApitype)(int apitype, const char * file, struct SceKernelLoadExecVSHParam * param) = NULL;
int sctrlKernelLoadExecVSHWithApitypePatched(int apitype, const char * file, struct SceKernelLoadExecVSHParam * param)
{
    cancelOverclock();
    return _sctrlKernelLoadExecVSHWithApitype(apitype, file, param);
}

int (*_sctrlKernelExitVSH)(struct SceKernelLoadExecVSHParam * param) = NULL;
int sctrlKernelExitVSHPatched(struct SceKernelLoadExecVSHParam * param)
{
    cancelOverclock();
    return _sctrlKernelExitVSH(param);
}

int (*_sceKernelExitGame)() = NULL;
int sceKernelExitGamePatched()
{
    cancelOverclock();
    return _sceKernelExitGame();
}

int (*_sceKernelExitGameWithStatus)(int) = NULL;
int sceKernelExitGameWithStatusPatched(int status)
{
    cancelOverclock();
    return _sceKernelExitGameWithStatus(status);
}

void ARKPSPOnSystemBootedHandler()
{
    // handle mscache
    if (se_config->msspeed){
        char* drv =
            (psp_model == PSP_GO && sctrlKernelBootFrom()==0x50)?
            "eflash0a0f1p" : "msstor0p";
        switch (se_config->msspeed){
            case 1:
                sctrlMsCacheInit(drv, MSCACHE_BUFSIZE_MIN);
                break;
            case 2:
                sctrlMsCacheInit(drv, MSCACHE_BUFSIZE_MED);
                break;
            case 3:
                sctrlMsCacheInit(drv, MSCACHE_BUFSIZE_MAX);
                break;
        }
    }

    if (se_config->overclock_cleanup){
        HIJACK_FUNCTION(K_EXTRACT_IMPORT(sctrlKernelLoadExecVSHWithApitype), sctrlKernelLoadExecVSHWithApitypePatched, _sctrlKernelLoadExecVSHWithApitype);
        HIJACK_FUNCTION(K_EXTRACT_IMPORT(sctrlKernelExitVSH), sctrlKernelExitVSHPatched, _sctrlKernelExitVSH);
        HIJACK_FUNCTION(sctrlHENFindFunction("sceLoadExec", "LoadExecForUser", 0x05572A5F), sceKernelExitGamePatched, _sceKernelExitGame);
        HIJACK_FUNCTION(sctrlHENFindFunction("sceLoadExec", "LoadExecForUser", 0x2AC9954B), sceKernelExitGameWithStatusPatched, _sceKernelExitGameWithStatus);
    }

    // Boot Complete Action done
    sctrlFlushCache();

    // Forward to previous Handler
    if (sysboot_prev) return sysboot_prev();
}

int (*prev_start)(int modid, SceSize argsize, void * argp, int * modstatus, SceKernelSMOption * opt) = NULL;
int StartModuleHandler(int modid, SceSize argsize, void * argp, int * modstatus, SceKernelSMOption * opt){

    SceModule* mod = (SceModule*) sceKernelFindModuleByUID(modid);
    if (mod && strcmp(mod->modname, "sceMediaSync") == 0 && se_config->umdregion){
        sctrlArkReplaceUmdKeys();
    }

    // forward to previous or default StartModule
    if (prev_start) return prev_start(modid, argsize, argp, modstatus, opt);
    return -1;
}

static int power_event_handler(int ev_id, char *ev_name, void *param, int *result){
    if (ev_id == 0x10000 && targetFreq > DEFAULT_FREQUENCY) { // first resume phase
        // the resume has put Sony's PLL multiplier back, get it ready again before doOverclock()
        prepareOverclock();
    }
    if (ev_id == 0x400000) { // resume complete
        // do overclock if enabled
        if (targetFreq > DEFAULT_FREQUENCY){ // overclock enabled
            currFreq = DEFAULT_FREQUENCY;
            doOverclock();
        }
        // disable LEDs
        if (se_config->noled && _sceSysconCtrlLEDOrig){
            for (int i=0; i<4; i++) _sceSysconCtrlLEDOrig(i, 0);
        }
    }
    return 0;
}

PspSysEventHandler g_power_event = {
    .size = sizeof(g_power_event),
    .name = "pspSysEvent",
    .type_mask = 0x00FFFF00, // both suspend / resume
    .handler = &power_event_handler,
};

void PSPSyspatchStart(){
    // Register Module Start Handler
    previous = sctrlHENSetStartModuleHandler(ARKPSPOnModuleStart);

    // Register custom start module
    prev_start = sctrlSetStartModuleExtra(StartModuleHandler);

    // Register system booted handler
    sysboot_prev = sctrlHENSetSystemBootedHandler(ARKPSPOnSystemBootedHandler);

    // Register Power Event Handler
    sceKernelRegisterSysEventHandler(&g_power_event);

    // Implement extra memory unlock
    HIJACK_FUNCTION(K_EXTRACT_IMPORT(sctrlHENApplyMemory), memoryHandlerPSP, _sctrlHENApplyMemory);

    // Implement overclocking code
    initOverclock();

    // Patch to load user plugins in highmem
    if (psp_model > PSP_1000){
        HIJACK_FUNCTION(K_EXTRACT_IMPORT(sceKernelAllocPartitionMemory), extraAllocPartitionMemory, origAllocPartitionMemory);
    }
}
