use eframe::egui::{Key, Modifiers};
use std::collections::HashSet;

pub fn egui_key_to_token(key: Key) -> Option<&'static str> {
    match key {
        Key::A => Some("A"),
        Key::B => Some("B"),
        Key::C => Some("C"),
        Key::D => Some("D"),
        Key::E => Some("E"),
        Key::F => Some("F"),
        Key::G => Some("G"),
        Key::H => Some("H"),
        Key::I => Some("I"),
        Key::J => Some("J"),
        Key::K => Some("K"),
        Key::L => Some("L"),
        Key::M => Some("M"),
        Key::N => Some("N"),
        Key::O => Some("O"),
        Key::P => Some("P"),
        Key::Q => Some("Q"),
        Key::R => Some("R"),
        Key::S => Some("S"),
        Key::T => Some("T"),
        Key::U => Some("U"),
        Key::V => Some("V"),
        Key::W => Some("W"),
        Key::X => Some("X"),
        Key::Y => Some("Y"),
        Key::Z => Some("Z"),
        Key::Num0 => Some("0"),
        Key::Num1 => Some("1"),
        Key::Num2 => Some("2"),
        Key::Num3 => Some("3"),
        Key::Num4 => Some("4"),
        Key::Num5 => Some("5"),
        Key::Num6 => Some("6"),
        Key::Num7 => Some("7"),
        Key::Num8 => Some("8"),
        Key::Num9 => Some("9"),
        Key::F1 => Some("F1"),
        Key::F2 => Some("F2"),
        Key::F3 => Some("F3"),
        Key::F4 => Some("F4"),
        Key::F5 => Some("F5"),
        Key::F6 => Some("F6"),
        Key::F7 => Some("F7"),
        Key::F8 => Some("F8"),
        Key::F9 => Some("F9"),
        Key::F10 => Some("F10"),
        Key::F11 => Some("F11"),
        Key::F12 => Some("F12"),
        Key::Insert => Some("Insert"),
        Key::Delete => Some("Delete"),
        Key::Home => Some("Home"),
        Key::End => Some("End"),
        Key::PageUp => Some("PageUp"),
        Key::PageDown => Some("PageDown"),
        Key::Space => Some("Space"),
        Key::Tab => Some("Tab"),
        Key::Backspace => Some("Backspace"),
        Key::Minus => Some("Minus"),
        Key::Plus | Key::Equals => Some("Equals"),
        Key::OpenBracket => Some("LBracket"),
        Key::CloseBracket => Some("RBracket"),
        Key::Backtick => Some("Grave"),
        _ => None,
    }
}

pub fn format_combo(mods: Modifiers, key: Key) -> Option<String> {
    let tok = egui_key_to_token(key)?;
    let mut parts = Vec::new();
    if mods.ctrl {
        parts.push("Ctrl");
    }
    if mods.alt {
        parts.push("Alt");
    }
    if mods.shift {
        parts.push("Shift");
    }
    parts.push(tok);
    Some(parts.join("+"))
}

pub fn find_conflicts(bindings: &[(&str, &str)]) -> Vec<String> {
    let mut seen = HashSet::new();
    let mut conflicts = Vec::new();
    for &(_name, combo) in bindings {
        let norm = combo.trim().to_ascii_lowercase();
        if norm.is_empty() {
            continue;
        }
        if !seen.insert(norm.clone()) {
            conflicts.push(combo.to_string());
        }
    }
    conflicts
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn formats_modifier_combo() {
        let mods = Modifiers {
            alt: true,
            ctrl: true,
            shift: false,
            mac_cmd: false,
            command: false,
        };
        assert_eq!(format_combo(mods, Key::F10).as_deref(), Some("Ctrl+Alt+F10"));
    }

    #[test]
    fn detects_duplicate_hotkeys() {
        let c = find_conflicts(&[
            ("Save", "Alt+F10"),
            ("Pause", "alt+f10"),
            ("Mic", "Alt+M"),
        ]);
        assert_eq!(c.len(), 1);
    }
}
