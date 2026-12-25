#pragma once

#include <cstddef>

#include <guiddef.h>

// {6F67E5C8-A873-4B69-8EC3-26DF00F642F1}
extern const CLSID CLSID_TekitoTextService;

// {8D99240A-5C9C-4ED8-8DE4-85F21DF23763}
extern const GUID GUID_TekitoEnglishProfile;

// {F3477C3B-E3D3-43F6-A5D7-9E64E2D7037B}
extern const GUID GUID_TekitoDisplayAttribute;

// {2876747C-FA52-4CCC-B308-F406190F8CDE}
extern const GUID GUID_TekitoJapaneseProfile;

// Japanese composition underlines: typed text, converted phrases, and the
// phrase being converted.
// {E311D134-838E-4469-BB18-0D14C4C25EF0}
extern const GUID GUID_TekitoDisplayAttributeInput;
// {3C0037CB-C327-4B7E-B2CF-137331C901A5}
extern const GUID GUID_TekitoDisplayAttributeConverted;
// {04CA9009-05C3-440D-B34F-9D1CE12362D5}
extern const GUID GUID_TekitoDisplayAttributeFocused;
extern const GUID GUID_TekitoDisplayAttributeSettled;
// The same underlines in the mode's colour (UserSettings::modeUnderlineColors):
// Mix's three, and English Auto's.
extern const GUID GUID_TekitoDisplayAttributeMixInput;
extern const GUID GUID_TekitoDisplayAttributeMixConverted;
extern const GUID GUID_TekitoDisplayAttributeMixFocused;
extern const GUID GUID_TekitoDisplayAttributeAuto;
extern const GUID GUID_TekitoDisplayAttributeMixEnglish;
extern const GUID GUID_TekitoDisplayAttributeMixEnglishFocused;
extern const GUID GUID_TekitoDisplayAttributeMixUndecided;
extern const GUID GUID_TekitoDisplayAttributeMixUndecidedFocused;
extern const GUID GUID_TekitoDisplayAttributeSettledUndecided;
extern const GUID GUID_TekitoDisplayAttributeSettledEnglish;
extern const GUID GUID_TekitoDisplayAttributeHeld;
extern const GUID GUID_TekitoDisplayAttributePending;
// Alt+カタカナひらがな (the ローマ字 key): かな入力 on or off.
extern const GUID GUID_TekitoKanaInputKey;
// Ctrl+F7: quick word registration (pre-filled with selected text).
extern const GUID GUID_TekitoQuickRegisterKey;

// The keys with Ctrl, Alt or Windows that switch modes, one each: TSF
// sends those to a text service only as preserved keys (the first is the
// switch key's from before the keymap, {3B1E7A52-9C4D-4E0B-8F21-6A5D2C9E4B17}).
inline constexpr std::size_t kModeKeyGuidCount = 8;
extern const GUID kModeKeyGuids[kModeKeyGuidCount];
