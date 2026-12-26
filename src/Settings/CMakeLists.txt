# The user's settings: each one defined once (SettingsSchema), English
# Auto's, Japanese mode's and Mix's apart, and how each mode takes them.
# The look presets (LookPresets) put several of them at once.
tekito_module(tekito_settings
    SOURCES
        SettingsSchema.cpp
        SettingsCode.cpp
        LookPresets.cpp
    DEPENDS tekito_engine
)
