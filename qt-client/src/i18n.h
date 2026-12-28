#pragma once

#include <QString>

namespace yiuk::i18n {

enum class Language {
    Chinese,
    English,
};

Language currentLanguage();
QString currentLanguageCode();
bool isEnglish();
void loadLanguage();
void setLanguage(Language language);
void setLanguageByCode(const QString &code);

inline QString text(const QString &zh, const QString &en) {
    return isEnglish() ? en : zh;
}

}  // namespace yiuk::i18n
