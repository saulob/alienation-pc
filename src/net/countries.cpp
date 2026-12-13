#include "net/countries.h"

#include <cctype>

namespace aln::net {

const std::vector<Country>& map_countries() {
    static const std::vector<Country> countries = {
        {"ae", "United Arab Emirates"}, {"ar", "Argentina"}, {"at", "Austria"}, {"au", "Australia"}, {"be", "Belgium"},
        {"bg", "Bulgaria"}, {"bh", "Bahrain"}, {"br", "Brazil"}, {"ca", "Canada"}, {"ch", "Switzerland"}, {"cl", "Chile"},
        {"cn", "China"}, {"co", "Colombia"}, {"cy", "Cyprus"}, {"cz", "Czechia"}, {"de", "Germany"}, {"dk", "Denmark"},
        {"es", "Spain"}, {"fi", "Finland"}, {"fr", "France"}, {"gb", "United Kingdom"}, {"gr", "Greece"},
        {"hk", "Hong Kong"}, {"hr", "Croatia"}, {"hu", "Hungary"}, {"id", "Indonesia"}, {"ie", "Ireland"},
        {"il", "Israel"}, {"in", "India"}, {"is", "Iceland"}, {"it", "Italy"}, {"jp", "Japan"}, {"kr", "South Korea"},
        {"kw", "Kuwait"}, {"lb", "Lebanon"}, {"lu", "Luxembourg"}, {"mt", "Malta"}, {"mx", "Mexico"}, {"my", "Malaysia"},
        {"nl", "Netherlands"}, {"no", "Norway"}, {"nz", "New Zealand"}, {"om", "Oman"}, {"pe", "Peru"}, {"pl", "Poland"},
        {"pt", "Portugal"}, {"qa", "Qatar"}, {"ro", "Romania"}, {"ru", "Russia"}, {"sa", "Saudi Arabia"}, {"se", "Sweden"},
        {"sg", "Singapore"}, {"si", "Slovenia"}, {"sk", "Slovakia"}, {"th", "Thailand"}, {"tr", "Turkey"}, {"tw", "Taiwan"},
        {"ua", "Ukraine"}, {"us", "United States"}, {"za", "South Africa"}};
    return countries;
}

std::string normalize_country(std::string_view text) {
    if (text.size() != 2) return {};
    std::string code;
    for (const char c : text) {
        if (!std::isalpha(static_cast<unsigned char>(c))) return {};
        code += char(std::tolower(static_cast<unsigned char>(c)));
    }
    return code;
}

bool is_map_country(std::string_view code) {
    for (const Country& country : map_countries())
        if (code == country.code) return true;
    return false;
}

} // namespace aln::net
