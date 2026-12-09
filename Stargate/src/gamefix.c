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

#include <string.h>
#include <strings.h>
#include <pspsdk.h>
#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <pspsysmem_kernel.h>
#include <pspthreadman_kernel.h>
#include <psputility_sysparam.h>

#include <cfwmacros.h>
#include <rebootexconfig.h>
#include <systemctrl.h>
#include <systemctrl_se.h>
#include <systemctrl_ark.h>

#include "main.h"


static struct {
    char* gameid;
    u8 mscache;
    u8 isocache;
} cache_blacklist[] = {
    {"ULES01154", 1, 1},
    {"ULUS10374", 1, 1},
    {"ULJM05290", 1, 1},
    {"ULUS10201", 0, 1},
    {"ULUS10328", 0, 1},
    {"ULES00968", 0, 1}
};

static struct {
    char* gameid;
    u8 umdspeed;
    u8 umdseek;
} umd_speed_gameid[] = {
    {"ULES00590", 1, 1},   // Aces of War (EU)
    {"ULJM05075", 1, 1}, // Aces of War (JP)
};

static struct {
    char* modname;
    u8 umdspeed;
    u8 umdseek;
} umd_speed_modname[] = {
    {"Megpoid", 1, 1},   // Megpoid the Music
    {"BAMG", 2, 2}, // Bust a Move Ghost
};


static int (*utilityGetParam)(int, int*) = NULL;
static int getParamFixed_ULJM05221(int param, int* value){
    int res = utilityGetParam(param, value);
    if (param == PSP_SYSTEMPARAM_ID_INT_LANGUAGE && *value > 1){
        *value = 0;
    }
    return res;
}

void applyFixesByModule(SceModule* mod){

    // Obtain game ID for other patches
    char* gameid = reboot_config->game_id;

    // fix black screen in Tekken 6
    if (strcmp(mod->modname, "tekken") == 0) {
        sctrlHookImportByNID(mod, "scePower", 0x34F9C463, (void*)222); // scePowerGetPllClockFrequencyInt
    }

    // remove "overclock" message in ATV PRO
    else if (strcmp(mod->modname, "ATVPRO") == 0){
        sctrlHookImportByNID(mod, "scePower", 0x843FBF43, (void*)0);   // scePowerSetCpuClockFrequency
        sctrlHookImportByNID(mod, "scePower", 0xFDB5BFE9, (void*)222); // scePowerGetCpuClockFrequencyInt
        sctrlHookImportByNID(mod, "scePower", 0xBD681969, (void*)111); // scePowerGetBusClockFrequencyInt
    }

    // disable anti-CFW code
    else if (strcasecmp(mod->modname, "DJMAX") == 0) {
        // Patch CFW dirs
        hide_cfw_folder(mod);
		//Read speed fixes under cmd 0x01F30003
    }

    // fix Pangya
    else if (strcmp(mod->modname, "projectg_psp") == 0){
        if (strcasecmp("ULUS10438", gameid) == 0) { // USA
            u32* patch_addr = (u32*)(mod->text_addr + 0x35fd88);
			patch_addr[0] = 0;
			patch_addr[2] = 0;
			patch_addr[4] = 0;
		} else if (strcasecmp("ULJM05440", gameid) == 0) { // JAPAN
            u32* patch_addr = (u32*)(mod->text_addr + 0x366498);
            patch_addr[0] = 0;
            patch_addr[2] = 0;
            patch_addr[4] = 0;
		} else if (strcasecmp("ULKS46164", gameid) == 0) { // KOREA
            u32* patch_addr = (u32*)(mod->text_addr + 0x363c50);
            patch_addr[0] = 0;
            patch_addr[2] = 0;
		}
    }

    // Patch Smakdown vs RAW 2010 & 2011 anti-CFW check (CPU speed)
    else if (strcmp(mod->modname, "mainPSP") == 0 &&
            (strcasecmp("ULES01472", gameid) == 0 ||
            strcasecmp("ULUS10543", gameid) == 0 ||
            strcasecmp("ULES01339", gameid) == 0 ||
            strcasecmp("ULUS10452", gameid) == 0 ))
    {
        sctrlHookImportByNID(mod, "scePower", 0x34F9C463, (void*)222); // scePowerGetPllClockFrequencyInt
        sctrlHookImportByNID(mod, "scePower", 0x843FBF43, (void*)0);   // scePowerSetCpuClockFrequency
        sctrlHookImportByNID(mod, "scePower", 0xFDB5BFE9, (void*)222); // scePowerGetCpuClockFrequencyInt
        sctrlHookImportByNID(mod, "scePower", 0xBD681969, (void*)111); // scePowerGetBusClockFrequencyInt
    }
    else if (se_config->umdseek == 0 && se_config->umdspeed == 0){
        // fix games with read speed issues
	    for (int i = 0; i < NELEMS(umd_speed_modname); i++) {
            if (strcmp(mod->modname, umd_speed_modname[i].modname) == 0 )
            {
                se_config->umdseek = umd_speed_modname[i].umdseek;
                se_config->umdspeed = umd_speed_modname[i].umdspeed;
                void (*SetUmdDelay)(int, int) = (void*)sctrlHENFindFunction("PRO_Inferno_Driver", "inferno_driver", 0xB6522E93);
                if (SetUmdDelay) {
                    SetUmdDelay(se_config->umdseek, se_config->umdspeed);
                }
            }
        }
    }

    sctrlFlushCache();
}

void applyFixesByGameId(){
    
    // Obtain game ID for other patches
    char* gameid = reboot_config->game_id;

    // Fix TwinBee Portable when not using English or Japanese language
    if (strcasecmp("ULJM05221", gameid) == 0){
        utilityGetParam = (void*)sctrlHENFindFunction("sceUtility_Driver", "sceUtility", 0xA5DA2406);
        sctrlHENPatchSyscall(utilityGetParam, getParamFixed_ULJM05221);
    }
    else if (se_config->umdseek == 0 && se_config->umdspeed == 0){
        // fix games with read speed issues
	    for (int i = 0; i < NELEMS(umd_speed_gameid); i++) {
            if (strcasecmp(gameid, umd_speed_gameid[i].gameid) == 0 )
            {
                se_config->umdseek = umd_speed_gameid[i].umdseek;
                se_config->umdspeed = umd_speed_gameid[i].umdspeed;
                void (*SetUmdDelay)(int, int) = (void*)sctrlHENFindFunction("PRO_Inferno_Driver", "inferno_driver", 0xB6522E93);
                if (SetUmdDelay) {
                    SetUmdDelay(se_config->umdseek, se_config->umdspeed);
                }
            }
        }
    }
    // patch games that have issues with cache
    else {
        for (int i = 0; i < NELEMS(cache_blacklist); i++){
            if (strcasecmp(cache_blacklist[i].gameid, gameid) == 0){
                if (cache_blacklist[i].mscache){
                    // disable mscache
                    se_config->msspeed = 0;
                    sctrlMsCacheInit(NULL, 0);
                }
                if (cache_blacklist[i].isocache){
                    // disable inferno cache
                    int (*CacheInit)(u32, u32, u32) = (void*)sctrlHENFindFunction("PRO_Inferno_Driver", "inferno_driver", 0x8CDE7F95);
                    if (CacheInit){
                        CacheInit(0, 0, 0);
                    }
                    se_config->iso_cache_type = 0;
                }
                break;
            }
        }
    }
}
