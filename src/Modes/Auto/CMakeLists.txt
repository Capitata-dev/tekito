# English Auto: the typing state machine, the keys, and English typing word
# by word (also an English word typed with Shift in Japanese).
tekito_module(tekito_mode_auto
    SOURCES
        EnglishKeys.cpp
        EnglishTyping.cpp
        InputStateMachine.cpp
    DEPENDS tekito_english tekito_keys
)
