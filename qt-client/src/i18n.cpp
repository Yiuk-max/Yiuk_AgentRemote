#include "i18n.h"

#include <QSettings>

namespace yiuk::i18n {

namespace {

constexpr const char *kLanguageKey = "ui/language";
Language g_language = Language::Chinese;

Language parseCode(const QString &code) {
    if (code.trimmed().compare(QLatin1String("en"), Qt::CaseInsensitive) == 0) {
        return Language::English;
    }
    return Language::Chinese;
}

QString codeFor(Language language) {
    return language == Language::English ? QStringLiteral("en") : QStringLiteral("zh");
}

}  // namespace

Language currentLanguage() {
    return g_language;
}

QString currentLanguageCode() {
    return codeFor(g_language);
}

bool isEnglish() {
    return g_language == Language::English;
}

void loadLanguage() {
    QSettings settings;
    g_language = parseCode(settings.value(QString::fromLatin1(kLanguageKey), QStringLiteral("zh")).toString());
}

void setLanguage(Language language) {
    g_language = language;
    QSettings settings;
    settings.setValue(QString::fromLatin1(kLanguageKey), codeFor(language));
    settings.sync();
}

void setLanguageByCode(const QString &code) {
    setLanguage(parseCode(code));
}

}  // namespace yiuk::i18n
