//! Leitor de JSON minimo: so o que as respostas do Termux:API precisam
//! (objetos planos, listas de strings). Nao e um parser completo.

/// Valor de uma chave de um objeto JSON plano. Strings voltam sem aspas.
pub fn get(json: &str, key: &str) -> Option<String> {
    let needle = format!("\"{}\"", key);
    let mut from = 0;
    while let Some(pos) = json[from..].find(&needle) {
        let after = from + pos + needle.len();
        let rest = json[after..].trim_start();
        if let Some(rest) = rest.strip_prefix(':') {
            return Some(read_value(rest.trim_start()));
        }
        from = after;
    }
    None
}

fn read_value(s: &str) -> String {
    if let Some(body) = s.strip_prefix('"') {
        let mut out = String::new();
        let mut chars = body.chars();
        while let Some(c) = chars.next() {
            match c {
                '"' => break,
                '\\' => match chars.next() {
                    Some('n') => out.push('\n'),
                    Some('t') => out.push('\t'),
                    Some(o) => out.push(o),
                    None => break,
                },
                _ => out.push(c),
            }
        }
        out
    } else {
        s.chars()
            .take_while(|c| !matches!(c, ',' | '}' | ']' | '\n' | '\r'))
            .collect::<String>()
            .trim()
            .to_string()
    }
}

/// Fatias "{ ... }" de primeiro nivel (para listas de objetos planos).
pub fn objects(json: &str) -> Vec<&str> {
    let mut v = Vec::new();
    let mut depth = 0usize;
    let mut start = 0usize;
    for (i, c) in json.char_indices() {
        match c {
            '{' => {
                if depth == 0 {
                    start = i;
                }
                depth += 1;
            }
            '}' => {
                if depth > 0 {
                    depth -= 1;
                    if depth == 0 {
                        v.push(&json[start..=i]);
                    }
                }
            }
            _ => {}
        }
    }
    v
}

/// Strings de um array: "chave": ["a", "b"]
pub fn string_array(json: &str, key: &str) -> Vec<String> {
    let needle = format!("\"{}\"", key);
    let pos = match json.find(&needle) {
        Some(p) => p,
        None => return Vec::new(),
    };
    let rest = &json[pos + needle.len()..];
    let open = match rest.find('[') {
        Some(b) => b,
        None => return Vec::new(),
    };
    let mut out = Vec::new();
    let mut chars = rest[open + 1..].chars();
    loop {
        match chars.next() {
            None | Some(']') => break,
            Some('"') => {
                let mut s = String::new();
                loop {
                    match chars.next() {
                        None | Some('"') => break,
                        Some('\\') => {
                            if let Some(o) = chars.next() {
                                s.push(o);
                            }
                        }
                        Some(c) => s.push(c),
                    }
                }
                out.push(s);
            }
            _ => {}
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn get_basico() {
        let j = "{\n  \"percentage\": 87,\n  \"status\": \"CHARGING\",\n  \"temperature\": 29.5\n}";
        assert_eq!(get(j, "percentage").as_deref(), Some("87"));
        assert_eq!(get(j, "status").as_deref(), Some("CHARGING"));
        assert_eq!(get(j, "temperature").as_deref(), Some("29.5"));
        assert_eq!(get(j, "nada"), None);
    }

    #[test]
    fn lista_de_objetos() {
        let j = "[ {\"stream\": \"music\", \"volume\": 5}, {\"stream\": \"ring\", \"volume\": 3} ]";
        let o = objects(j);
        assert_eq!(o.len(), 2);
        assert_eq!(get(o[1], "stream").as_deref(), Some("ring"));
    }

    #[test]
    fn array_de_strings() {
        let j = "{ \"sensors\": [ \"A b\", \"C\" ] }";
        assert_eq!(string_array(j, "sensors"), vec!["A b".to_string(), "C".to_string()]);
    }
}
