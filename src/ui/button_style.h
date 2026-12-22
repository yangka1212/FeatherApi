#pragma once

#include "ui/theme.h"

namespace ui::theme {

enum class ButtonVariant { Primary, Secondary, Toolbar, Cancel, Dialog, EnvironmentPrimary, Environment, EnvironmentDelete };

struct ButtonState {
    bool hot;
    bool pressed;
    bool disabled;
    bool focused;
};

struct ButtonColors {
    COLORREF fill, border, text;
};

inline COLORREF fieldBorder(bool focused, bool hot, COLORREF normal=COLOR_INPUT_BORDER) {
    return focused ? COLOR_ACCENT : (hot ? COLOR_HOT_BORDER : normal);
}

inline ButtonColors buttonColors(ButtonVariant variant, ButtonState state) {
    const bool hot=state.hot && !state.disabled;
    const auto text=state.disabled ? COLOR_DISABLED_TEXT : (hot ? COLOR_PRIMARY : COLOR_SECONDARY);
    const auto fill=state.pressed ? COLOR_BUTTON_PRESSED : (hot ? COLOR_BUTTON_HOT : COLOR_WHITE);
    switch(variant) {
    case ButtonVariant::Primary: {
        const auto face=state.disabled ? COLOR_ACCENT_DISABLED :
            (state.pressed ? COLOR_ACCENT_PRESSED : (hot ? COLOR_ACCENT_HOT : COLOR_ACCENT));
        return {face, face, state.disabled ? COLOR_DISABLED_TEXT : COLOR_WHITE};
    }
    case ButtonVariant::Toolbar:
        return {fill, fieldBorder(false, hot, COLOR_TOOLBAR_BORDER), text};
    case ButtonVariant::Cancel:
        return {hot || state.pressed ? fill : COLOR_DISABLED_FACE, COLOR_TOOLBAR_BORDER,
                state.disabled ? COLOR_DISABLED_TEXT : COLOR_SECONDARY};
    case ButtonVariant::EnvironmentPrimary: {
        const auto face=state.pressed ? COLOR_ACCENT_PRESSED : COLOR_ACCENT;
        return {face, face, state.disabled ? COLOR_ENV_DISABLED : COLOR_WHITE};
    }
    case ButtonVariant::Environment:
    case ButtonVariant::EnvironmentDelete:
        return {state.pressed ? COLOR_HOVER : COLOR_WHITE, COLOR_ENV_BORDER,
                state.disabled ? COLOR_ENV_DISABLED :
                (variant==ButtonVariant::EnvironmentDelete ? COLOR_ENV_DELETE : COLOR_PRIMARY)};
    case ButtonVariant::Dialog:
        return {fill, fieldBorder(state.focused, hot, COLOR_BORDER), COLOR_PRIMARY};
    case ButtonVariant::Secondary:
        return {state.disabled ? COLOR_DISABLED_FACE : fill, fieldBorder(state.focused, hot, COLOR_BORDER), text};
    }
    return {COLOR_WHITE, COLOR_BORDER, COLOR_PRIMARY};
}

} // namespace ui::theme
