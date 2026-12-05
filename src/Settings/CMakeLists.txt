# The user's settings: each one defined once (SettingsSchema), English
# Auto's, Japanese mode's and Mix's apart, and how each mode takes them.
tekito_module(tekito_settings
    SOURCES
        SettingsSchema.cpp
    DEPENDS tekito_engine
)
