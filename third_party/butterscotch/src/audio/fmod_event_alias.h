#ifndef _BS_FMOD_EVENT_ALIAS_H_
#define _BS_FMOD_EVENT_ALIAS_H_

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static inline void FmodEventAlias_normalize(const char* source, char* destination,
                                             size_t destinationSize) {
    if (destinationSize == 0) return;
    if (source != NULL &&
        tolower((unsigned char)source[0]) == 'm' &&
        tolower((unsigned char)source[1]) == 'u' && source[2] == '_') {
        source += 3;
    } else if (source != NULL &&
               tolower((unsigned char)source[0]) == 's' &&
               tolower((unsigned char)source[1]) == 'f' &&
               tolower((unsigned char)source[2]) == 'x' && source[3] == '_') {
        source += 4;
    }
    size_t out = 0;
    while (source != NULL && *source != '\0' && out + 1 < destinationSize) {
        const unsigned char ch = (unsigned char)*source++;
        if (isalnum(ch)) destination[out++] = (char)tolower(ch);
    }
    destination[out] = '\0';
}

static inline bool FmodEventAlias_matchesNumberedVariant(const char* requested,
                                                          const char* mappedKey) {
    char requestedNormalized[128];
    char mappedNormalized[128];
    FmodEventAlias_normalize(requested, requestedNormalized, sizeof(requestedNormalized));
    FmodEventAlias_normalize(mappedKey, mappedNormalized, sizeof(mappedNormalized));
    size_t mappedLength = strlen(mappedNormalized);
    bool removedDigit = false;
    while (mappedLength > 0 && isdigit((unsigned char)mappedNormalized[mappedLength - 1])) {
        mappedNormalized[--mappedLength] = '\0';
        removedDigit = true;
    }
    return removedDigit && requestedNormalized[0] != '\0' &&
           strcmp(requestedNormalized, mappedNormalized) == 0;
}

typedef struct {
    const char* requested;
    const char* mappedKey;
} FmodEventExplicitAlias;

static inline const char* FmodEventAlias_explicitTarget(const char* requested) {
    static const FmodEventExplicitAlias aliases[] = {
        { "tutorial", "mu_funiculi" },
        { "pillarmusic", "mu_pizzatime" },
        { "characterselect", "59_bonus_choosing_the_toppings" },
        { "credits", "pizza_tower_ost_-_bye_bye_there" },
        { "ending", "pizza_tower_ost_-_bye_bye_there" },
        { "entrancesecret", "pizza_tower_-_entrance_secret_v1" },
        { "fakepepambient", "pt_scary_ambient_draft_1" },
        { "finalescape", "byebyethere_remix_2_new_mix" },
        { "finalhallway", "chase_theme_loop" },
        { "forestsecret", "pizza_tower_-_a_secret_in_the_trees" },
        { "freezersecret", "pizza_tower_-_a_frozen_secret" },
        { "golf", "mu_minigolf" },
        { "golfsecret", "pizza_tower_-_a_secret_hole_in_one" },
        { "graveyardsecret", "pizza_tower_-_an_undead_secret" },
        { "halloween2023", "final_the_runner_10_15_2023_halloween_event_2023(1)" },
        { "halloweenpause", "secret_lockin_v1a" },
        { "industrialsecret", "pizza_tower_-_an_industry_secret" },
        /* Original music.bank event:/music/intro sample (FMOD Studio 2.02.09). */
        { "intro", "pizza_tower_ost_-_time_for_a_smackdown" },
        { "kidspartychase", "chase_theme_loop" },
        { "kidspartysecret", "pizza_tower_-_whats_on_the_kids_menu" },
        { "peppinohouse", "good_eating" },
        { "pepperman", "pizza_tower_ost_-_pepperman_strikes" },
        { "pizzaface", "pizza_tower_ost_-_unexpectancy_part_1_of_3" },
        { "pizzatimenoise", "world_wide_noise_v6_yo_how_many_times_am_i_just_gonna_keep_chan" },
        { "rank", "mu_rankd" },
        { "secretworld", "secret_level_intro" },
        { "sewersecret", "secret_sewer" },
        { "spacesecret", "pizza_tower_-_a_secret_you_dont_want_to_find" },
        { "street", "pig_city" },
        { "streetsecret", "pizza_tower_-_a_secret_in_these_streets" },
        { "warsecret", "pizza_tower_-_a_war_secret" },
        { "beachsecret", "plage noise" },
        { "charge", "enemycharge" },
        { "superjump", "sfx_superjumpprep" },
        { "slide", "sfx_machslide" },
        { "bump", "sfx_bumpwall" },
        { "rushdownloop", "rushdown1" },
        { "rushdownhit", "rushdownend1" },
        { "moving", "pizzafacemoving" },
        { "wallbounce", "sfx_bumpwall" },
        { "firemouthjump", "firemouth" },
        { "freefall", "windloop" },
        { "bellcollect", "bellcollectsmall" },
        { "bossbeaten", "boss_beaten_jingle" },
        { "thunder", "sfx_thundercloud" },
        { "crouchslide", "sfx_machslide" },
        { "divebomb", "dive" },
        { "spin", "airspin" },
        { "deflate", "city_rat_baloon_deflate" },
        { "back", "menuback" },
        { "lightswitch", "menulightswitch" },
        { "pepgustavointro", "peppino_gustavo_switching_song" },
        { "captaingoblinshoot", "cannon_goblins_fire" },
        { "fakesanta", "santa" },
        { "golfjingle", "jingle_0" },
        { "johndead", "johnending1" },
        { "slidermusic", "menumove" },
        { "slidersfx", "menumove" },
        { "slidersfxmaster", "menumove" },
        { "bombfuse", "fuse" },
        { "outtransfo", "detransfo" },
        { "grabcancel", "machcancel2" },
        { "kill", "sfx_killenemy" },
        { "splat", "sfx_bumpwall" },
        { "stomp", "sfx_stompenemy" },
        { "gusrun", "sfx_step" },
        { "myea", "voice-01" },
    };
    char key[128];
    if (requested == NULL) return NULL;
    FmodEventAlias_normalize(requested, key, sizeof(key));
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i) {
        char aliasKey[128];
        FmodEventAlias_normalize(aliases[i].requested, aliasKey, sizeof(aliasKey));
        if (strcmp(key, aliasKey) == 0) return aliases[i].mappedKey;
    }
    return NULL;
}

static inline const char* FmodEventAlias_explicitPathTarget(const char* eventPath) {
    static const FmodEventExplicitAlias aliases[] = {
        { "event:/sfx/ratmount/ball", "ratmountball" },
        { "event:/sfx/cheese/ball", "cheeseball" },
        { "event:/sfx/ui/select", "menuselect1" },
    };
    if (eventPath == NULL) return NULL;
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i) {
        const char* left = eventPath;
        const char* right = aliases[i].requested;
        while (*left != '\0' && *right != '\0' &&
               tolower((unsigned char)*left) == tolower((unsigned char)*right)) {
            ++left;
            ++right;
        }
        if (*left == '\0' && *right == '\0') return aliases[i].mappedKey;
    }
    return NULL;
}

static inline bool FmodEventAlias_matches(const char* requested, const char* mappedKey) {
    char requestedNormalized[128];
    char mappedNormalized[128];
    FmodEventAlias_normalize(requested, requestedNormalized, sizeof(requestedNormalized));
    FmodEventAlias_normalize(mappedKey, mappedNormalized, sizeof(mappedNormalized));
    return requestedNormalized[0] != '\0' && strcmp(requestedNormalized, mappedNormalized) == 0;
}

#endif
