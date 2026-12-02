/* SPDX-License-Identifier: MIT */
/* 05.18: the DXVK options every program in the title starts with (DXVK_CONFIG).
 *
 * dxvk.enableDescriptorBuffer=False. With descriptor buffers, DXVK asks the driver for each descriptor with
 * vkGetDescriptorEXT. Nothing can batch that call, since its result is needed at once. Each miss in the PE descriptor
 * cache was one crossing to the unix side, on DXVK's submit thread. In GTA IV's city (run-0109, 05.11), that
 * meant 4,448 misses and 4,570 crossings per frame: the thread was at 91% of a core, at 13-16 fps. With descriptor
 * sets (DXVK's other path, updated through templates that the Vulkan batch records), the same scene in run-0114
 * (05.12, DXVK_CONFIG from gpu-env.txt) had 85 crossings per frame and averaged 28.9 fps instead of 21.0.
 *
 * Not per game. DXVK keeps its configuration per process, and the title's programs share one
 * (pw_compiler_policy.h), so a per-game value would follow the next program. The cost is per descriptor, not
 * per game. The 32-bit fallback profile of the hardware runs up to 05.11 shows vkGetDescriptorEXT crossing in
 * every DXVK program it saw: VirtuaFighter3, PES 2013, Left 4 Dead 2, Worms, CoD, Alan Wake, Portal 2, Half-Life 2
 * and Alice, at tens to over a thousand per frame. 64-bit programs make the same call per miss, as a unix call
 * without the WoW64 cost; their profile does not record it.
 *
 *
 * An explicit DXVK_CONFIG (gpu-env.txt, or a starter's variables) keeps its own value for each option it names.
 * The defaults it does not name are added before the compiler policy's generated suffix, if there is one,
 * because pw_compiler_clean drops everything from that mark onwards. */
#ifndef HW_DXVK_DEFAULTS_H
#define HW_DXVK_DEFAULTS_H

#include <stddef.h>
#include <string.h>

#define HW_DXVK_DEFAULTS "dxvk.enableDescriptorBuffer=False"
#define HW_DXVK_POLICY_MARK ";[__orbisdesk_compiler_policy_v1__]"   /* = PW_COMPILER_MARK */

/* 1 when `config` (a DXVK_CONFIG value, options separated by ';') sets the option `name`, of `length` bytes */
static int hw_dxvk_names(const char *config, const char *name, size_t length)
{
    const char *p = config;
    while (p && *p)
    {
        while (*p == ' ' || *p == '\t' || *p == ';') p++;
        if (!strncmp(p, name, length))
        {
            const char *q = p + length;
            while (*q == ' ' || *q == '\t') q++;
            if (*q == '=') return 1;
        }
        p = strchr(p, ';');
    }
    return 0;
}

/* Writes "--env=DXVK_CONFIG=<value>" into out: `user` (NULL when none) with the defaults it does not name.
 * Returns 1, or 0 when that does not fit `capacity` (the caller then keeps the user's value as it is). */
static int hw_dxvk_config(const char *user, char *out, size_t capacity)
{
    static const char prefix[] = "--env=DXVK_CONFIG=";
    const char *mark = user ? strstr(user, HW_DXVK_POLICY_MARK) : NULL;
    size_t head = user ? (mark ? (size_t)(mark - user) : strlen(user)) : 0, used;
    const char *option = HW_DXVK_DEFAULTS;

    if (capacity < sizeof(prefix) + head) return 0;
    memcpy(out, prefix, sizeof(prefix) - 1);
    used = sizeof(prefix) - 1;
    if (head) memcpy(out + used, user, head);
    used += head;
    while (*option)
    {
        const char *end = strchr(option, ';'), *eq = strchr(option, '=');
        size_t length = end ? (size_t)(end - option) : strlen(option);
        if (eq && (size_t)(eq - option) < length && !(user && hw_dxvk_names(user, option, (size_t)(eq - option))))
        {
            int separator = used > sizeof(prefix) - 1 && out[used - 1] != ';';
            if (used + separator + length + 1 > capacity) return 0;
            if (separator) out[used++] = ';';
            memcpy(out + used, option, length);
            used += length;
        }
        option += length + (end ? 1 : 0);
    }
    if (mark)
    {
        size_t tail = strlen(mark);
        if (used + tail + 1 > capacity) return 0;
        memcpy(out + used, mark, tail);
        used += tail;
    }
    out[used] = 0;
    return 1;
}

#endif
