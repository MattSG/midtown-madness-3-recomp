#include <string.h>
#include "recomp_types.h"
#include "guest_state.h"
#include "guest_strings.h"

extern void sub_0011C194_original(void);
extern void sub_00016148(void);

/* The normal catalog enumerator already accepts additional Cars/Tweak/<name>.txt.
 * Retail compressed locale resources contain no strings for the new IDs.
 * Extend only the variant localization keys; every other lookup retains the
 * original implementation. All installed languages use these vehicle names.
 * The output is constructed by the same guest UTF-16 string helper used by
 * the original lookup's missing-key path, so guest allocation and destruction
 * retain their normal ownership. No host pointers enter guest strings. */
static const struct {
    const char *key;
    const char *value;
} car_names[] = {
    { "SID_CAR_MF_9004", "Panoz" },
    { "SID_CAR_MODEL_9004", "GTR-1" },
    { "SID_CAR_SHORT_9004", "Panoz GTR-1" },
    { "SID_CAR_MF_9005", "McLaren" },
    { "SID_CAR_MODEL_9005", "F1" },
    { "SID_CAR_SHORT_9005", "McLaren F1" },
    { "SID_CAR_MF_9006", "Formula" },
    { "SID_CAR_MODEL_9006", "1" },
    { "SID_CAR_SHORT_9006", "Formula 1" },
    { "SID_CAR_MF_9009", "Ford" },
    { "SID_CAR_MODEL_9009", "GT" },
    { "SID_CAR_SHORT_9009", "Ford GT" },
    { "SID_CAR_MF_9010", "McLaren" },
    { "SID_CAR_MODEL_9010", "Senna" },
    { "SID_CAR_SHORT_9010", "McLaren Senna" },
    { "SID_CAR_MF_9011", "McLaren" },
    { "SID_CAR_MODEL_9011", "Senna GTR" },
    { "SID_CAR_SHORT_9011", "McLaren Senna GTR" },
    { "SID_CAR_MF_9012", "Ferrari" },
    { "SID_CAR_MODEL_9012", "FXX K" },
    { "SID_CAR_SHORT_9012", "Ferrari FXX K" },
    { "SID_CAR_MF_9013", "Koenigsegg" },
    { "SID_CAR_MODEL_9013", "Regera" },
    { "SID_CAR_SHORT_9013", "Koenigsegg Regera" },
    { "SID_CAR_MF_9014", "Lamborghini" },
    { "SID_CAR_MODEL_9014", "Aventador" },
    { "SID_CAR_SHORT_9014", "Lamborghini Aventador" }
};

/* Texts about Microsoft's service, for what the linked players have instead, and
 * the help for Options without the game demos (mm3_menu_cuts.c).
 * Latin-1, in the order of the game's language number (3C5648). */
static const struct {
    const char *key;
    const char *value[5];
} online_texts[] = {
    { "SID_OL_ERROR_NO_ACCOUNT", {
        "To play online, choose Host or Join under Network in the launcher.",
        "Pour jouer en ligne, choisissez Host ou Join sous Network dans le launcher.",
        "Um online zu spielen, im Launcher unter Network Host oder Join w\xe4hlen.",
        "Per giocare online, scegli Host o Join in Network nel launcher.",
        "Para jugar en l\xednea, elige Host o Join en Network en el launcher." } },
    { "SID_OL_NO_FRIENDS", {
        "Nobody else is linked yet. Friends appear here once they join you.",
        "Personne d'autre n'est encore connect\xe9. Vos amis apparaissent ici d\xe8s qu'ils vous rejoignent.",
        "Noch ist niemand verbunden. Freunde erscheinen hier, sobald sie beitreten.",
        "Nessun altro \xe8 ancora collegato. Gli amici compaiono qui quando si uniscono a te.",
        "A\xfan no hay nadie m\xe1s conectado. Tus amigos aparecen aqu\xed cuando se unen a ti." } },
    { "SID_OFT_OPTIONS", {
        "Adjust gameplay settings as well as view credits and the Midtown Madness Bonus Movie.",
        "R\xe9glez les options de jeu, et regardez les cr\xe9" "dits et le film bonus de Midtown Madness.",
        "Spieleinstellungen \xe4ndern sowie Credits und den Midtown Madness-Bonusfilm ansehen.",
        "Regola le impostazioni di gioco e guarda i titoli di coda e il filmato bonus di Midtown Madness.",
        "Ajusta las opciones de juego y mira los cr\xe9" "ditos y el v\xed" "deo extra de Midtown Madness." } }
};

/* "Select a gamertag, or press Y to create a new account." offers something that is
 * not there: only the first part is kept, whose end is known in each language. */
static void without_new_account(uint32_t output, uint32_t key)
{
    static const char *const parts[] = { ", or ", " ou ", " oder ", " o " };
    uint32_t n = MEM32(output + 0x14), text = MEM32(output + 0x18) >= 8 ? MEM32(output + 4) : output + 4, at, i, k;
    if (!xbox_guest_cstring_equals(key, "SID_OL_SELECT_ACCOUNT")) return;
    for (at = 0; at + 1 < n; ++at)
        for (i = 0; i < 4; ++i) {
            for (k = 0; parts[i][k] && at + k < n && MEM16(text + (at + k) * 2) == (uint8_t)parts[i][k]; ++k) {}
            if (parts[i][k]) continue;
            MEM16(text + at * 2) = '.';
            MEM16(text + at * 2 + 2) = 0;
            MEM32(output + 0x14) = at + 1;
            return;
        }
}

void sub_0011C194(void)
{
    uint32_t entry_sp = g_esp;
    uint32_t output = MEM32(entry_sp + 4u);
    uint32_t key = MEM32(entry_sp + 8u);
    const char *value = NULL;
    size_t i;

    /* The guest key is NUL-terminated by the existing locale API. Prefix
     * matching bounds every read to the exact custom key, including its NUL. */
    for (i = 0; i < sizeof car_names / sizeof car_names[0]; ++i)
        if (xbox_guest_cstring_equals(key, car_names[i].key)) {
            value = car_names[i].value;
            break;
        }
    for (i = 0; !value && i < sizeof online_texts / sizeof online_texts[0]; ++i)
        if (xbox_guest_cstring_equals(key, online_texts[i].key) && MEM32(0x3C5648u) < 5)
            value = online_texts[i].value[MEM32(0x3C5648u)];
    if (!value) {
        sub_0011C194_original();
        without_new_account(output, key);
        return;
    }

    {
        xbox_guest_state guest;
        uint32_t text = entry_sp - 256u;

        xbox_guest_state_save(&guest);
        /* Reserve the text above the helper's argument/callee frames. */
        g_esp = text;
        xbox_guest_write_utf16_ascii(text, value);
        g_eax = output;
        PUSH32(g_esp, text);
        PUSH32(g_esp, 0x0011C1BEu); /* original UTF-16 constructor return site */
        sub_00016148();

        xbox_guest_state_restore(&guest, output);
        g_esp = entry_sp + 12u; /* lookup's RET 8 */
    }
}
