/*
 * This file is part of PRO CFW.

 * PRO CFW is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.

 * PRO CFW is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with PRO CFW. If not, see <http://www.gnu.org/licenses/ .
 */

#include <stdio.h>
#include <string.h>
#include <pspsdk.h>
#include <pspkernel.h>
#include <psputilsforkernel.h>

#include <cfwmacros.h>
#include <systemctrl.h>
#include <systemctrl_se.h>
#include <systemctrl_ark.h>

#include "modulemanager.h"
#include "cryptography.h"
#include "mediasync.h"
#include "rebootex.h"
#include "sysmem.h"
#include "psnfix.h"
#include "loadexec.h"
#include "gameinfo.h"
#include "controller.h"
#include "systemctrl_private.h"
#include "np9660.h"


extern void extendUtilityModules();
extern u32 sctrlHENFakeDevkitVersion();
extern int is_plugins_loading;
extern SEConfigARK se_config;


SYSBOOT_HANDLER on_system_booted_handler = NULL;

#ifdef DEBUG
#include <pspdisplay.h>
#include <tinyfont.h>
#include <colordebugger.h>
// for screen debugging
int (* DisplaySetFrameBuf)(void*, int, int, int) = NULL;
#endif


static unsigned int fakeFindFunction(char * szMod, char * szLib, unsigned int nid){
    if (nid == 0x221400A6 && strcmp(szMod, "SystemControl") == 0)
        return 0; // Popsloader V4 looks for this function to check for ME, let's pretend ARK doesn't have it ;)
    return sctrlHENFindFunction(szMod, szLib, nid);
}

int _sceChkreg_6894A027(u8* a0, u32 a1){
    if (a0 && a1 == 0){
        *a0 = 1;
        return 0;
    }
    return -1;
}

static void patch_dve(void)
{
    u32 fp1 = sctrlHENFindFunction("sceDisplay_Service", "sceDve_driver", 0x77832653);
    if (fp1 && _lw(fp1 + 0x10) == 0x00808021)
        _sw(0x00008021, fp1 + 0x10);

    u32 fp2 = sctrlHENFindFunction("sceDisplay_Service", "sceDve_driver", 0x253B69B6);
    if (fp2 && _lw(fp2 + 0x1C) == 0x00A08821 && _lw(fp2 + 0x2C) == 0x00C08021)
    {
        _sw(0x00008821, fp2 + 0x1C);
        _sw(0x00008021, fp2 + 0x2C);
    }
}

void patch_qaflags(){
    u32 fp;

    // sceChkregGetPsCode
    fp = sctrlHENFindFunction("sceChkreg", "sceChkreg_driver", 0x6894A027);

    if (fp) {
        _sw(JUMP(_sceChkreg_6894A027), fp);
        _sw(NOP, fp+4);
    }
}

// Module Start Handler
static int ARKSyspatchOnModuleStart(SceModule * mod)
{

    // System fully booted Status
    static int booted = 0;

    patchGameInfoGetter(mod);

    // Fix 6.60 plugins on 6.61
    if (is_plugins_loading){
        sctrlHookImportByNID(mod,
            (IS_KERNEL_ADDR(mod->text_addr))?
                "SysMemForKernel" : "SysMemUserForUser",
            0x3FC9AE6A,
            &sctrlHENFakeDevkitVersion
        );
    }

    #ifdef DEBUG
    if (sceKernelFindModuleByName("vsh_module") == NULL){
        if (DisplaySetFrameBuf)
            DisplaySetFrameBuf((void *)0x04000000, 512, PSP_DISPLAY_PIXEL_FORMAT_8888, 1);
        colorDebug(0);
        tinyFontPrintTextScreenBuf((void *)0x44000000, msx, 10, 10, mod->modname, 0xFFFFFFFF, NULL);
    }
    #endif

    if (strcmp(mod->modname, "sceDisplay_Service") == 0)
    {
        #ifdef DEBUG
        // can use screen now
        DisplaySetFrameBuf = (void*)sctrlHENFindFunction("sceDisplay_Service", "sceDisplay", 0x289D82FE);
        #endif
        patch_dve();
        goto flush;
    }

    if (strcmp(mod->modname, "sceController_Service") == 0){
        // Allow exiting through key combo
        patchController(mod);
        goto flush;
    }

    if(strcmp(mod->modname, "sceLoadExec") == 0)
    {
        // Find Reboot Loader Function
        OrigLoadReboot = (void *)mod->text_addr;
        // Patch loadexec
        patchLoadExec(mod, (u32)LoadReboot, (u32)sctrlHENFindFunction("sceThreadManager", "ThreadManForKernel", 0xF6427665), 3);

        // Hijack all execute calls
        extern int (* _sceLoadExecVSHWithApitype)(int, const char*, struct SceKernelLoadExecVSHParam*, unsigned int);
        extern int sctrlKernelLoadExecVSHWithApitype(int apitype, const char * file, struct SceKernelLoadExecVSHParam * param);
        u32 _LoadExecVSHWithApitype = sctrlHENFindFirstJAL(sctrlHENFindFunction("sceLoadExec", "LoadExecForKernel", 0xD8320A28));
        HIJACK_FUNCTION(_LoadExecVSHWithApitype, sctrlKernelLoadExecVSHWithApitype, _sceLoadExecVSHWithApitype);

        // Hijack exit calls
        extern int (*_sceKernelExitVSH)(void*);
        extern int sctrlKernelExitVSH(struct SceKernelLoadExecVSHParam *param);
        u32 _KernelExitVSH = sctrlHENFindFunction("sceLoadExec", "LoadExecForKernel", 0x08F7166C);
        HIJACK_FUNCTION(_KernelExitVSH, sctrlKernelExitVSH, _sceKernelExitVSH);
        goto flush;
    }

    if (strcmp(mod->modname, "sceImpose_Driver") == 0){
        // Handle extra ram setting
        switch (se_config.high_memory_use){
            case HIGHMEM_FORCE_16: sctrlHENApplyMemory(40); break;
            case HIGHMEM_FORCE_MAX: sctrlHENApplyMemory(MAX_HIGH_MEMSIZE); break;
        }
    }

    // Media Sync about to start...
    if(strcmp(mod->modname, "sceMediaSync") == 0)
    {
        // Patch mediasync.prx
        patchMediaSync(mod);
        // Exit Handler
        goto flush;
    }

    // MesgLed Cryptography about to start...
    if(strcmp(mod->modname, "sceMesgLed") == 0)
    {
        // Patch mesg_led_01g.prx
        patchMesgLed(mod);
        // Exit Handler
        goto flush;
    }

    // unlocks mp3 variable bitrate and qwerty osk on old games/homebrew
    if (strcmp(mod->modname, "sceMp3_Library") == 0 || strcmp(mod->modname, "sceVshOSK_Module") == 0){
        sctrlHookImportByNID(mod, "SysMemUserForUser", 0xFC114573, &sctrlHENFakeDevkitVersion);
        goto flush;
    }

    if (strcmp(mod->modname, "sceNpSignupPlugin_Module") == 0) {
        patch_npsignup(mod);
        goto flush;
    }

    if (strcmp(mod->modname, "sceVshNpSignin_Module") == 0) {
        patch_npsignin(mod);
        goto flush;
    }

    if (strcmp(mod->modname, "sceNp") == 0) {
        patch_np(mod, 9, 90);
        goto flush;
    }

    if (strcmp(mod->modname, "sceNp9660_driver") == 0) {
        patch_np9660(mod);
    }

    if (strcmp(mod->modname, "popsloader") == 0 || strcmp(mod->modname, "popscore") == 0){
        // fix for 6.60 check on 6.61
        sctrlHookImportByNID(mod, "SysMemForKernel", 0x3FC9AE6A, &sctrlHENFakeDevkitVersion);
        // fix to prevent ME detection
        sctrlHookImportByNID(mod, "SystemCtrlForKernel", 0x159AF5CC, &fakeFindFunction);
        goto flush;
    }

    // Boot Complete Action not done yet
    if(booted == 0)
    {
        // Boot is complete
        if(sctrlHENIsSystemBooted())
        {
            // remember last played game
            if (sceKernelInitKeyConfig() != PSP_INIT_KEYCONFIG_VSH && !sctrlArkIsLauncher()){
                rebootex_config.last_played.apitype = sceKernelInitApitype();
                memcpy(rebootex_config.last_played.game_id, rebootex_config.game_id, 10);
                strcpy(rebootex_config.last_played.path, sceKernelInitFileName());
            }

            // extend utility modules
            extendUtilityModules();

            // patch QA flags settings
            if (se_config.qaflags){
                patch_qaflags();
            }

            // handle UMD seek and UMD speed settings
            if (se_config.umdseek || se_config.umdspeed){
                se_config.iso_cache_type = 0;
                void (*SetUmdDelay)(int, int) = (void*)sctrlHENFindFunction("PRO_Inferno_Driver", "inferno_driver", 0xB6522E93);
                if (SetUmdDelay) SetUmdDelay(se_config.umdseek, se_config.umdspeed);
            }

            // handle inferno cache settings
            if (se_config.iso_cache_type){
                extern int p2_size;
                if (p2_size>24 || se_config.high_memory_use >= HIGHMEM_FORCE_16){
                    se_config.iso_cache_partition = 2;
                }
                // set cache policy first
                int (*CacheSetPolicy)(int) = (void*)sctrlHENFindFunction("PRO_Inferno_Driver", "inferno_driver", 0xC0736FD6);
                if (CacheSetPolicy){
                    CacheSetPolicy(se_config.iso_cache_type);
                }
                // enable cache
                int (*CacheInit)(u32, u32, u32) = (void*)sctrlHENFindFunction("PRO_Inferno_Driver", "inferno_driver", 0x8CDE7F95);
                if (CacheInit){
                    CacheInit((u32)se_config.iso_cache_size_kb*1024, se_config.iso_cache_num, se_config.iso_cache_partition);
                }
            }

            // handle CPU speed settings
            switch (se_config.cpubus_clock){
                case CPU_BUS_CLOCK_333:    sctrlHENSetSpeed(333, 166); break;
                case CPU_BUS_CLOCK_222:    sctrlHENSetSpeed(222, 111); break;
                case CPU_BUS_CLOCK_133:    sctrlHENSetSpeed(133, 66);  break;
                case CPU_BUS_CLOCK_CUSTOM:
                    sctrlHENSetSpeed(
                        se_config.custom_cpu_clock,
                        se_config.custom_bus_clock
                    );
                    break;
            }

            if (on_system_booted_handler)
                on_system_booted_handler();

            ark_config.recovery = 0; // reset recovery mode for next reboot

            // Boot Complete Action done
            booted = 1;
            goto flush;
        }
    }

    // No need to flush
    goto exit;

flush:
    // Flush Cache
    sctrlFlushCache();

exit:
    return 0;
}

// Add Module Start Patcher
void syspatchInit(void)
{
    // Register Module Start Handler
    sctrlHENSetStartModuleHandler(ARKSyspatchOnModuleStart);
}
