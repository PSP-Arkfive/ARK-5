#include <stdio.h>
#include <string.h>
#include <pspkernel.h>
#include <pspidstorage.h>
#include <pspsysmem_kernel.h>

#include <systemctrl.h>
#include <cfwmacros.h>

// Credits to @Moment

static unsigned char wpa2_seed[] = { 
    0x5c, 0xf7, 0x15, 0x51, 0xa2, 0x56, 0x46, 0x30,
    0x25, 0xe2, 0x80, 0x43, 0x8a, 0xf5, 0x74, 0xdc,
    0xd8, 0xaf, 0xe6, 0x2e, 0xca, 0xab, 0x52, 0x8f,
    0x8a, 0x11, 0x93, 0x07, 0x74, 0x54, 0x12, 0xf7
};

static const unsigned char rsn_info[] = { 
    0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 
    0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 
    0xac, 0x02, 0x00, 0x00 
};

// When an access point offers AES under both WPA and WPA2, sceWlan_Driver drops the WPA2 half and
// associates using WPA, but the patches below then do a WPA2 handshake, so it never connects.
// This is the code making that choice (sceWlan_Driver 6.61, text + 0x8414).
// Analysis by Jakub Kozlowski: https://github.com/kubukoz/psp-wpa2first (Apache License 2.0)
static const u32 wlan_wpa_choice[] = {
    0x93A500B0, // lbu   $a1, 0xB0($sp)
    0x93A200A8, // lbu   $v0, 0xA8($sp)
    0x31E30008, // andi  $v1, $t7, 0x8
    0x30A40008, // andi  $a0, $a1, 0x8
    0xA3A300AA, // sb    $v1, 0xAA($sp) <- connections using TKIP join here, with $v1 = 0 or 4
    0x1040FFF4, // beqz  $v0, -0xC
    0xA3A400B0, // sb    $a0, 0xB0($sp)
    0x93B800AE, // lbu   $t8, 0xAE($sp)
    0x5300FFF2, // beqzl $t8, -0xE
    0x8E640184, // lw    $a0, 0x184($s3)
    0x10600004, // beqz  $v1, +4        <- if not taken, WPA2 is dropped
    0x00000000, // nop
    0xA3A000AE, // sb    $zero, 0xAE($sp)
};

// The code reading each scan result (sceWlan_Driver 6.61, text + 0x12f48). It skips the name, channel and
// security of any network announcing 385 bytes or more of information, so those can't be found.
static const u32 wlan_scan_limit[] = {
    0x91CA0000, // lbu   $t2, 0($t6)
    0x260B0008, // addiu $t3, $s0, 8
    0x3071FFFF, // andi  $s1, $v1, 0xFFFF
    0xAE4A002C, // sw    $t2, 0x2C($s2)
    0x256C0002, // addiu $t4, $t3, 2
    0x2E2A0181, // sltiu $t2, $s1, 385
};

// Returns the address of the code, or 0 unless it is found exactly once.
static u32 findCode(SceModule *mod, const u32 *code, u32 size)
{
    if (mod == NULL || mod->text_size < size) return 0;

    u32 found = 0;
    u32 last = mod->text_addr + mod->text_size - size;
    for (u32 addr = mod->text_addr; addr <= last; addr += 4){
        u32 i = 0;
        while (i < size && _lw(addr + i) == code[i/4]) i += 4;
        if (i == size){
            if (found) return 0; // ambiguous
            found = addr;
        }
    }
    return found;
}

// Make sceWlan_Driver keep WPA2 instead of WPA on mixed networks, only for connections using AES.
void patchWlanPreferWpa2(SceModule *mod)
{
    u32 addr = findCode(mod, wlan_wpa_choice, sizeof(wlan_wpa_choice));
    if (addr == 0) return;

    // $a0 is loaded at the destination anyway, so the delay slot is free to keep only the TKIP bit of $v1
    _sw(0x1300FFF1, addr + 8*4); // beqz $t8, -0xF
    _sw(0x30630004, addr + 9*4); // andi $v1, $v1, 0x4
}

// Make sceWlan_Driver read scan results of any size (2304 is the most a WiFi frame can hold).
// Reading is still limited to the data received.
void patchWlanScanLimit(SceModule *mod)
{
    u32 addr = findCode(mod, wlan_scan_limit, sizeof(wlan_scan_limit));
    if (addr == 0) return;

    _sw(0x2E2A0901, addr + 5*4); // sltiu $t2, $s1, 2305
}

// We're only interested in the WiFi network module (sceNetApctl_Library)
void patchSceNetWpa2(SceModule *mod)
{
    
    // Patch return value (li v0, 4). Then WPA2 will be recognised as WPA!
    _sw(LI_V0(4), mod->text_addr + 0x14dc);

    // Patch header length (0x75)
    _sw(0x24050075, mod->text_addr + 0xef88);

    // Set EAPOL key type to 2 (WPA2 handshake)
    _sw(0x24190002, mod->text_addr + 0x0000ef98);

    // Set EAPOL key data length to 0x16
    _sw(0x24080016, mod->text_addr + 0xf038);

    // Define RSN tag (48)
    _sw(0x24060030, mod->text_addr + 0xf054);

    // Define RSN tag length (20)
    _sw(0x24050014, mod->text_addr + 0xf058);

    // Fill in RSN information. Goes over an unused string, as the original data is still needed for WPA
    u32 rsn_addr = mod->text_addr + 0x118A0;
    memcpy((char *)rsn_addr, rsn_info, sizeof(rsn_info));
    _sw(0x3C030000 | ((rsn_addr + 0x8000) >> 16), mod->text_addr + 0xf060); // lui $v1
    _sw(0x24650000 | (rsn_addr & 0xFFFF), mod->text_addr + 0xf074); // addiu $a1, $v1

    // Ensure RSN info gets copied properly
    _sw(0x24060014, mod->text_addr + 0xf06c);

    // Replace WPA2 seed
    memcpy((char *)mod->text_addr + 0x11880, wpa2_seed, sizeof(wpa2_seed));

    // Kill stores over our EAPOL 2 key to prevent issues
    _sw(0, mod->text_addr + 0xf18c);
    _sw(0, mod->text_addr + 0xf0b0);
    _sw(0, mod->text_addr + 0xf0bc);
    _sw(0, mod->text_addr + 0xf0c0);
    _sw(0, mod->text_addr + 0xf0c8);
    _sw(0, mod->text_addr + 0xf0cc);
    _sw(0, mod->text_addr + 0xf168);

    // Use the group cipher of the access point, TKIP on many mixed networks. It has to match the one
    // sceWlan_Driver sent on association, or the access point rejects the handshake.
    static const u32 group_cipher[] = {
        0x924402BF, // lbu  $a0, 0x2BF($s2) <- group ciphers announced under WPA2
        0x24020002, // li   $v0, 2          <- TKIP
        0x30830008, // andi $v1, $a0, 0x8
        0x14600008, // bnez $v1, +8         <- AES, which is already set
        0x30830004, // andi $v1, $a0, 0x4
        0x10600006, // beqz $v1, +6
        0x00000000, // nop
        0xA24201DA, // sb   $v0, 0x1DA($s2) <- group cipher in the RSN information
        0x00000000, // nop
        0x00000000, // nop
        0x00000000, // nop
        0x00000000, // nop
    };
    for (int i = 0; i < NELEMS(group_cipher); i++){
        _sw(group_cipher[i], mod->text_addr + 0xf07c + i*4);
    }

    // Fix MIC size (should match WPA2 standard)
    _sb(0x79, mod->text_addr + 0xf104);
    _sb(0x75, mod->text_addr + 0xf134);

    // Change EAPOL type to RSN Key (ensures WPA2 handshake)
    _sb(0x02, mod->text_addr + 0xf1e8);
    _sb(0x02, mod->text_addr + 0xf680);
    _sb(0x02, mod->text_addr + 0xf344);

    // Accept both WPA and WPA2 key types on the first message, so WPA networks still work
    _sw(0x50000007, mod->text_addr + 0xe0d4); // beqzl $zero, +7

    // Set security flag
    _sh(0x308, mod->text_addr + 0xf220);

    // WPA2 doesn't use EAPOL start, so disable it
    _sw(0, mod->text_addr + 0xe9f8);

    // APs using WPA2 won't send a GTK update immediately, so skip waiting for it
    uintptr_t end_msg_4 = mod->text_addr + 0xf464;
    _sw(0x3C050000 | (end_msg_4 >> 16), mod->text_addr + 0xf2e0);
    _sw(0x34A50000 | (end_msg_4 & 0xFFFF), mod->text_addr + 0xf2e4);
    _sw(0x00A00008, mod->text_addr + 0xf2e8);
    _sw(0x02009825, mod->text_addr + 0xf2ec);
}
