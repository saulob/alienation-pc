#include "league_names.h"

#include <string.h>

#define KEY 4u
#define HEAD 6u
#define FIRST_TEXT 16u
#define MARK 4u /* where a text has a button or a colour; the byte before the text counts them */
#define UNUSED_DROPPED 16

/* The texts "TIER0 LEAGUE" to "TIER8 LEAGUE", then "TIER0" to "TIER8". */
static const uint8_t kKeys[ALN_LEAGUE_NAMES][KEY] = {
    {0x27, 0x62, 0xda, 0x3d},
    {0x49, 0x01, 0xad, 0x25},
    {0xe7, 0x91, 0xf7, 0x22},
    {0x78, 0x5a, 0x1f, 0x02},
    {0x6f, 0x80, 0xfa, 0xd6},
    {0x95, 0x28, 0x4c, 0xd7},
    {0x01, 0x33, 0xf9, 0x05},
    {0x52, 0x55, 0x56, 0x8b},
    {0xa3, 0x86, 0x55, 0x39},
    {0xc9, 0x05, 0xc4, 0x8a},
    {0x6c, 0x4f, 0x43, 0xac},
    {0x9f, 0x00, 0x6b, 0x16},
    {0x7c, 0xe3, 0x42, 0xe0},
    {0xa3, 0x0c, 0x9c, 0x21},
    {0xe8, 0x4c, 0xde, 0x51},
    {0x2b, 0x20, 0xa3, 0x93},
    {0xb3, 0x46, 0x4d, 0xa3},
    {0x97, 0x0f, 0x5c, 0xf4},
};

/* "menu__missions__difficulty_level2", "..._level4", "..._level5" and "..._level6" */
static const uint8_t kProfessionalKey[KEY] = {0x86, 0x06, 0x9d, 0xdc};
static const uint8_t kExpertKey[KEY] = {0x6d, 0x59, 0xe6, 0x69};
static const uint8_t kMasterKey[KEY] = {0x26, 0x28, 0x91, 0xe9};
static const uint8_t kLegendKey[KEY] = {0x3d, 0x68, 0x86, 0xd9};
/* "remove_core_highlight", a word of the scripts of 1.00 that no text goes by */
static const uint8_t kRemoveCoreKey[KEY] = {0xde, 0xad, 0xd6, 0x00};
/* "Squad_Prompt", another one */
static const uint8_t kMakeSquadKey[KEY] = {0x60, 0x2b, 0xa3, 0x98};
#define SQUARE "<<CTRL_SQUARE>>"
#define TRIANGLE "<<CTRL_TRIANGLE>>"

static const AlnLeagueNames kBlocks[] = {
    /* Português (Brasil) */
    {"CUSA00062-1.00", 0x3ad979c0u, 75116u, 179125u, 1175u, 0xa87dc4c2u,
     {"LIGA DE BRONZE", "LIGA DE PRATA", "LIGA DE OURO", "LIGA DE PLATINA", "LIGA DE DIAMANTE", "LIGA GUERREIRA", "LIGA ESPECIALISTA", "LIGA MESTRE", "LIGA ELITE",
      "BRONZE", "PRATA", "OURO", "PLATINA", "DIAMANTE", "GUERREIRO", "ESPECIALISTA", "MESTRE", "ELITE"},
     "ESPECIALISTA", "MESTRE", "LENDA", "Remover núcleo", "Criar esquadrão", NULL},
    /* 繁體中文 */
    {"CUSA00062-1.00", 0x3ada9f80u, 68111u, 148035u, 1065u, 0xc1be4898u,
     {"青銅聯賽", "白銀聯賽", "黃金聯賽", "白金聯賽", "鑽石聯賽", "戰士聯賽", "專家聯賽", "大師聯賽", "菁英聯賽",
      "青銅", "白銀", "黃金", "白金", "鑽石", "戰士", "專家", "大師", "菁英"},
     "專家", "大師", "傳奇", "移除能量核", "建立小隊", "專業"},
    /* Dansk */
    {"CUSA00062-1.00", 0x3adba9c0u, 74529u, 172032u, 1166u, 0x1092656eu,
     {"BRONZE-LIGA", "SØLV-LIGA", "GULD-LIGA", "PLATIN-LIGA", "DIAMANT-LIGA", "KRIGER-LIGA", "EXPERT-LIGA", "MESTER-LIGA", "ELITE-LIGA",
      "BRONZE", "SØLV", "GULD", "PLATIN", "DIAMANT", "KRIGER", "EXPERT", "MESTER", "ELITE"},
     "EKSPERT", "MESTER", "LEGENDE", "Fjern kerne", "Opret hold", NULL},
    /* Deutsch */
    {"CUSA00062-1.00", 0x3adccd40u, 78781u, 186501u, 1232u, 0x4eb89d77u,
     {"BRONZELIGA", "SILBERLIGA", "GOLDLIGA", "PLATINLIGA", "DIAMANTLIGA", "KRIEGERLIGA", "EXPERTENLIGA", "MEISTERLIGA", "ELITELIGA",
      "BRONZE", "SILBER", "GOLD", "PLATIN", "DIAMANT", "KRIEGER", "EXPERTE", "MEISTER", "ELITE"},
     "EXPERTE", "MEISTER", "LEGENDE", "Kern entfernen", "Trupp gründen", NULL},
    /* English */
    {"CUSA00062-1.00", 0x3ade0140u, 82724u, 190967u, 1294u, 0xee00b45bu,
     {"BRONZE LEAGUE", "SILVER LEAGUE", "GOLD LEAGUE", "PLATINUM LEAGUE", "DIAMOND LEAGUE", "WARRIOR LEAGUE", "EXPERT LEAGUE", "MASTER LEAGUE", "ELITE LEAGUE",
      "BRONZE", "SILVER", "GOLD", "PLATINUM", "DIAMOND", "WARRIOR", "EXPERT", "MASTER", "ELITE"},
     "EXPERT", "MASTER", "LEGEND", "Remove Core", "Create Squad", NULL},
    /* Español */
    {"CUSA00062-1.00", 0x3adf44c0u, 75325u, 181247u, 1178u, 0x0126d0d8u,
     {"LIGA BRONCE", "LIGA PLATA", "LIGA ORO", "LIGA PLATINO", "LIGA DIAMANTE", "LIGA DE GUERREROS", "LIGA DE EXPERTOS", "LIGA DE MAESTROS", "LIGA DE ÉLITE",
      "BRONCE", "PLATA", "ORO", "PLATINO", "DIAMANTE", "GUERRERO", "EXPERTO", "MAESTRO", "ÉLITE"},
     "EXPERTO", "MAESTRO", "LEYENDA", "Quitar núcleo", "Crear escuadrón", NULL},
    /* Suomi */
    {"CUSA00062-1.00", 0x3ae06b40u, 74831u, 173574u, 1170u, 0xe6f468e5u,
     {"PRONSSISARJA", "HOPEASARJA", "KULTASARJA", "PLATINASARJA", "TIMANTTISARJA", "SOTURISARJA", "SPESIALISTISARJA", "MESTARISARJA", "ELIITTISARJA",
      "PRONSSI", "HOPEA", "KULTA", "PLATINA", "TIMANTTI", "SOTURI", "SPESIALISTI", "MESTARI", "ELIITTI"},
     "EKSPERTTI", "MESTARI", "LEGENDA", "Poista ydin", "Luo ryhmä", NULL},
    /* Français */
    {"CUSA00062-1.00", 0x3ae18fc0u, 78456u, 191629u, 1227u, 0x86bd66b2u,
     {"LIGUE BRONZE", "LIGUE ARGENT", "LIGUE OR", "LIGUE PLATINE", "LIGUE DIAMANT", "LIGUE GUERRIER", "LIGUE EXPERT", "LIGUE MAÎTRE", "LIGUE ÉLITE",
      "BRONZE", "ARGENT", "OR", "PLATINE", "DIAMANT", "GUERRIER", "EXPERT", "MAÎTRE", "ÉLITE"},
     "EXPERT", "MAÎTRE", "LÉGENDE", "Retirer la cellule", "Créer une escouade", NULL},
    /* Italiano */
    {"CUSA00062-1.00", 0x3ae2c280u, 77895u, 186761u, 1218u, 0xa0cb9935u,
     {"LEGA BRONZO", "LEGA ARGENTO", "LEGA ORO", "LEGA PLATINO", "LEGA DIAMANTE", "LEGA GUERRIERI", "LEGA ESPERTO", "LEGA MASTER", "LEGA ÉLITE",
      "BRONZO", "ARGENTO", "ORO", "PLATINO", "DIAMANTE", "GUERRIERO", "ESPERTO", "MASTER", "ÉLITE"},
     "ESPERTO", "MAESTRO", "LEGGENDA", "Rimuovi nucleo", "Crea squadra", NULL},
    /* 日本語 */
    {"CUSA00062-1.00", 0x3ae3f300u, 61493u, 160679u, 962u, 0x08a6a7bau,
     {"ブロンズリーグ", "シルバーリーグ", "ゴールドリーグ", "プラチナリーグ", "ダイヤモンドリーグ", "ウォーリアーリーグ", "エキスパートリーグ", "マスターリーグ", "エリートリーグ",
      "ブロンズ", "シルバー", "ゴールド", "プラチナ", "ダイヤモンド", "ウォーリアー", "エキスパート", "マスター", "エリート"},
     "エキスパート", "マスター", "レジェンド", "コアを外す", "分隊を作る", NULL},
    /* 한국어 */
    {"CUSA00062-1.00", 0x3ae4e380u, 64863u, 165685u, 1015u, 0x91ea8bacu,
     {"브론즈 리그", "실버 리그", "골드 리그", "플래티넘 리그", "다이아몬드 리그", "전사 리그", "숙련병 리그", "전문병 리그", "정예병 리그",
      "브론즈", "실버", "골드", "플래티넘", "다이아몬드", "전사", "숙련병", "전문병", "정예병"},
     "전문가", "마스터", "레전드", "코어 제거", "분대 만들기", NULL},
    /* Español (Latinoamérica) */
    {"CUSA00062-1.00", 0x3ae5e140u, 75885u, 182857u, 1187u, 0x0a295922u,
     {"LIGA DE BRONCE", "LIGA DE PLATA", "LIGA DE ORO", "LIGA DE PLATINO", "LIGA DE DIAMANTE", "LIGA DE GUERREROS", "LIGA DE EXPERTOS", "LIGA DE MAESTROS", "LIGA DE ÉLITE",
      "BRONCE", "PLATA", "ORO", "PLATINO", "DIAMANTE", "GUERRERO", "EXPERTO", "MAESTRO", "ÉLITE"},
     "EXPERTO", "MAESTRO", "LEYENDA", "Quitar núcleo", "Crear pelotón", NULL},
    /* Nederlands */
    {"CUSA00062-1.00", 0x3ae70a00u, 73359u, 172679u, 1147u, 0x552bf0bdu,
     {"BRONS", "ZILVER", "GOUD", "PLATINA", "DIAMANT", "STRIJDER", "EXPERT", "MEESTER", "ELITE",
      "BRONS", "ZILVER", "GOUD", "PLATINA", "DIAMANT", "STRIJDER", "EXPERT", "MEESTER", "ELITE"},
     "EXPERT", "MEESTER", "LEGENDE", "Kern verwijderen", "Team maken", NULL},
    /* Norsk */
    {"CUSA00062-1.00", 0x3ae828c0u, 74303u, 172994u, 1162u, 0xf5a6d2f5u,
     {"Bronse", "Sølv", "Gull", "Platina", "Diamant", "Kriger", "Ekspert", "Mester", "Elite",
      "Bronse", "Sølv", "Gull", "Platina", "Diamant", "Kriger", "Ekspert", "Mester", "Elite"},
     "EKSPERT", "MESTER", "LEGENDE", "Fjern kjerne", "Opprett tropp", NULL},
    /* Polski */
    {"CUSA00062-1.00", 0x3ae94b40u, 79155u, 178841u, 1238u, 0xe693f49fu,
     {"BRĄZOWA LIGA", "SREBRNA LIGA", "ZŁOTA LIGA", "PLATYNOWA LIGA", "DIAMENTOWA LIGA", "LIGA WOJOWNIKA", "LIGA EKSPERTA", "LIGA MISTRZA", "LIGA ELITY",
      "BRĄZ", "SREBRO", "ZŁOTO", "PLATYNA", "DIAMENT", "WOJOWNIK", "EKSPERT", "MISTRZ", "ELITA"},
     "EKSPERT", "MISTRZ", "LEGENDA", "Usuń rdzeń", "Utwórz oddział", NULL},
    /* Português (Portugal) */
    {"CUSA00062-1.00", 0x3aea80c0u, 75509u, 180809u, 1181u, 0x56eb1d73u,
     {"LIGA DE BRONZE", "LIGA DE PRATA", "LIGA DE OURO", "LIGA DE PLATINA", "LIGA DE DIAMANTE", "LIGA GUERREIRA", "LIGA DE PERITOS", "LIGA MESTRE", "LIGA DE ELITE",
      "BRONZE", "PRATA", "OURO", "PLATINA", "DIAMANTE", "GUERREIRO", "PERITO", "MESTRE", "ELITE"},
     "PERITO", "MESTRE", "LENDA", "Remover núcleo", "Criar esquadrão", NULL},
    /* Русский */
    {"CUSA00062-1.00", 0x3aeba800u, 84513u, 255097u, 1322u, 0x03aea251u,
     {"БРОНЗОВАЯ ЛИГА", "СЕРЕБРЯНАЯ ЛИГА", "ЗОЛОТАЯ ЛИГА", "ПЛАТИНОВАЯ ЛИГА", "АЛМАЗНАЯ ЛИГА", "ВОИНСКАЯ ЛИГА", "ЛИГА ЭКСПЕРТОВ", "ЛИГА МАСТЕРОВ", "ЭЛИТНАЯ ЛИГА",
      "БРОНЗА", "СЕРЕБРО", "ЗОЛОТО", "ПЛАТИНА", "АЛМАЗ", "ВОИН", "ЭКСПЕРТ", "МАСТЕР", "ЭЛИТА"},
     "ЭКСПЕРТ", "МАСТЕР", "ЛЕГЕНДА", "Извлечь ядро", "Создать отряд", NULL},
    /* Svenska */
    {"CUSA00062-1.00", 0x3aecf280u, 74415u, 174626u, 1164u, 0x849cc5a5u,
     {"BRONSLIGA", "SILVERLIGA", "GULDLIGA", "PLATINALIGA", "DIAMANTLIGA", "KRIGARLIGA", "EXPERTLIGA", "MÄSTARLIGA", "ELITLIGA",
      "BRONS", "SILVER", "GULD", "PLATINA", "DIAMANT", "KRIGARE", "EXPERT", "MÄSTARE", "ELIT"},
     "EXPERT", "MÄSTARE", "LEGEND", "Ta bort kärna", "Skapa trupp", NULL},
    /* Português (Brasil) */
    {"CUSA04430-1.00", 0x3c053c00u, 76133u, 182452u, 1191u, 0x53905c3cu, {NULL}, "ESPECIALISTA", "MESTRE", "LENDA", NULL, NULL, NULL},
    /* 繁體中文 */
    {"CUSA04430-1.00", 0x3c0665c0u, 72701u, 160103u, 1137u, 0x91f44679u, {NULL}, "專家", "大師", "傳奇", NULL, NULL, NULL},
    /* Dansk */
    {"CUSA04430-1.00", 0x3c078200u, 75305u, 174764u, 1178u, 0xf2c0e780u, {NULL}, "EKSPERT", "MESTER", "LEGENDE", NULL, NULL, NULL},
    /* Deutsch */
    {"CUSA04430-1.00", 0x3c08a880u, 79628u, 189418u, 1245u, 0xfd0cd5fau, {NULL}, "EXPERTE", "MEISTER", "LEGENDE", NULL, NULL, NULL},
    /* English */
    {"CUSA04430-1.00", 0x3c09dfc0u, 84164u, 194473u, 1316u, 0x410368e0u, {NULL}, "EXPERT", "MASTER", "LEGEND", NULL, NULL, NULL},
    /* Español */
    {"CUSA04430-1.00", 0x3c0b28c0u, 76139u, 184144u, 1191u, 0x8ff3de9eu, {NULL}, "EXPERTO", "MAESTRO", "LEYENDA", NULL, NULL, NULL},
    /* Suomi */
    {"CUSA04430-1.00", 0x3c0c5280u, 75615u, 176333u, 1183u, 0xb3f3cd19u, {NULL}, "EKSPERTTI", "MESTARI", "LEGENDA", NULL, NULL, NULL},
    /* Français */
    {"CUSA04430-1.00", 0x3c0d7a40u, 79316u, 194616u, 1241u, 0x35587572u, {NULL}, "EXPERT", "MAÎTRE", "LÉGENDE", NULL, NULL, NULL},
    /* Italiano */
    {"CUSA04430-1.00", 0x3c0eb080u, 78760u, 189606u, 1232u, 0x746ade0cu, {NULL}, "ESPERTO", "MAESTRO", "LEGGENDA", NULL, NULL, NULL},
    /* 日本語 */
    {"CUSA04430-1.00", 0x3c0fe480u, 71082u, 192509u, 1112u, 0x1fa443d4u, {NULL}, "エキスパート", "マスター", "レジェンド", NULL, NULL, NULL},
    /* 한국어 */
    {"CUSA04430-1.00", 0x3c10fa80u, 76259u, 198423u, 1193u, 0xf0702a7du, {NULL}, "전문가", "마스터", "레전드", NULL, NULL, NULL},
    /* Español (Latinoamérica) */
    {"CUSA04430-1.00", 0x3c1224c0u, 76921u, 186230u, 1203u, 0xbf45ab30u, {NULL}, "EXPERTO", "MAESTRO", "LEYENDA", NULL, NULL, NULL},
    /* Nederlands */
    {"CUSA04430-1.00", 0x3c135180u, 74134u, 175508u, 1160u, 0xb52e5478u, {NULL}, "EXPERT", "MEESTER", "LEGENDE", NULL, NULL, NULL},
    /* Norsk */
    {"CUSA04430-1.00", 0x3c147380u, 75163u, 175786u, 1176u, 0x2860347fu, {NULL}, "EKSPERT", "MESTER", "LEGENDE", NULL, NULL, NULL},
    /* Polski */
    {"CUSA04430-1.00", 0x3c159980u, 79939u, 181586u, 1250u, 0xa0d02766u, {NULL}, "EKSPERT", "MISTRZ", "LEGENDA", NULL, NULL, NULL},
    /* Português (Portugal) */
    {"CUSA04430-1.00", 0x3c16d200u, 76341u, 183663u, 1194u, 0xd4bd343fu, {NULL}, "PERITO", "MESTRE", "LENDA", NULL, NULL, NULL},
    /* Русский */
    {"CUSA04430-1.00", 0x3c17fc80u, 85638u, 258672u, 1339u, 0x2596de50u, {NULL}, "ЭКСПЕРТ", "МАСТЕР", "ЛЕГЕНДА", NULL, NULL, NULL},
    /* Svenska */
    {"CUSA04430-1.00", 0x3c194b40u, 75223u, 177408u, 1177u, 0x3d09e2f2u, {NULL}, "EXPERT", "MÄSTARE", "LEGEND", NULL, NULL, NULL},
};

const AlnLeagueNames *aln_league_names(const char *build, size_t *count) {
    const AlnLeagueNames *first = NULL;
    *count = 0;
    for (size_t i = 0; build && i < sizeof(kBlocks) / sizeof(*kBlocks); ++i) {
        if (strcmp(build, kBlocks[i].build)) continue;
        if (!first) first = &kBlocks[i];
        ++*count;
    }
    return first;
}

static size_t find_text(const uint8_t *data, size_t size, const uint8_t *key) {
    uint8_t head[1 + HEAD] = {0};
    memcpy(head + 1, key, KEY);
    for (size_t at = 0; at + sizeof(head) < size; ++at)
        if (!memcmp(data + at, head, sizeof(head))) return at + sizeof(head);
    return 0;
}

/* Leaves out texts the game itself calls unused, for the room of the new ones. */
static size_t drop_unused(uint8_t *data, size_t size) {
    static const char kText[] = "\0\0NOT USED IN GAME";
    int left = UNUSED_DROPPED;
    for (size_t at = FIRST_TEXT; left && at + KEY + sizeof(kText) <= size;) {
        if (memcmp(data + at + KEY, kText, sizeof(kText))) {
            const size_t text = at + HEAD + MARK * data[at + KEY + 1];
            const uint8_t *end = text < size ? (const uint8_t *)memchr(data + text, 0, size - text) : NULL;
            if (!end) break;
            at = (size_t)(end - data) + 1;
            continue;
        }
        size -= KEY + sizeof(kText);
        memmove(data + at, data + at + KEY + sizeof(kText), size - at);
        --left;
    }
    return size;
}

/* Adds a text at the end, with the button it starts with if there is one; the new size, or 0 without room for it. */
static size_t add_text(uint8_t *data, size_t size, size_t capacity, const uint8_t *key, const char *button, const char *text) {
    const size_t marked = strlen(button), length = strlen(text) + 1, mark = marked ? MARK : 0, space = marked ? 1 : 0;
    if (find_text(data, size, key) || capacity < size || capacity - size < HEAD + mark + marked + space + length) return 0;
    memcpy(data + size, key, KEY);
    data[size + KEY] = 0;
    data[size + KEY + 1] = marked ? 1 : 0;
    size += HEAD;
    if (marked) {
        const uint8_t place[MARK] = {0, 0, 0, (uint8_t)marked};
        memcpy(data + size, place, MARK);
        memcpy(data + size + MARK, button, marked);
        data[size + MARK + marked] = ' ';
        size += MARK + marked + space;
    }
    memcpy(data + size, text, length);
    return size + length;
}

/* Writes another text where the one of `key` stands; the new size, or 0 without the text or room for it. */
static size_t replace_text(uint8_t *data, size_t size, size_t capacity, const uint8_t *key, const char *text) {
    const size_t at = find_text(data, size, key), length = strlen(text);
    const uint8_t *end = at ? (const uint8_t *)memchr(data + at, 0, size - at) : NULL;
    if (!end || capacity < size || capacity - size < length) return 0;
    const size_t tail = (size_t)(end - data);
    memmove(data + at + length, data + tail, size - tail);
    memcpy(data + at, text, length);
    return at + length + (size - tail);
}

size_t aln_league_names_apply(uint8_t *data, size_t size, size_t capacity, const AlnLeagueNames *names) {
    if (!data || size < 16) return 0;
    for (size_t i = 0; names->text[0] && i < ALN_LEAGUE_NAMES; ++i) {
        size = replace_text(data, size, capacity, kKeys[i], names->text[i]);
        if (!size) return 0;
    }
    if (names->professional) {
        size = replace_text(data, size, capacity, kProfessionalKey, names->professional);
        if (!size) return 0;
    }
    size = drop_unused(data, size);
    size = add_text(data, size, capacity, kExpertKey, "", names->expert);
    if (size) size = add_text(data, size, capacity, kMasterKey, "", names->master);
    if (size) size = add_text(data, size, capacity, kLegendKey, "", names->legend);
    if (size && names->remove_core) size = add_text(data, size, capacity, kRemoveCoreKey, SQUARE, names->remove_core);
    if (size && names->make_squad) size = add_text(data, size, capacity, kMakeSquadKey, TRIANGLE, names->make_squad);
    if (!size) return 0;
    for (int i = 0; i < 4; ++i) data[8 + i] = (uint8_t)(size >> (8 * i));
    return size;
}
