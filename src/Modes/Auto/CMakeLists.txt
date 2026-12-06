# English Auto: the typing state machine.
tekito_module(tekito_mode_auto
    SOURCES
        EnglishKeys.cpp
        InputStateMachine.cpp
    DEPENDS tekito_english tekito_keys
)
