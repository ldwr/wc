pub enum JsonToken {
    LBrace,
    RBrace,
    LBracket,
    RBracket,
    Colon,
    Comma,
    String(str),
    Number(f64),
    Bool(bool),
    Null,
    Eof,
}

pub struct JsonLexer {
    src: []u8,
    pos: usize,
}

impl JsonLexer {
    pub fn new(src: []u8) -> JsonLexer {
        return JsonLexer { src: src, pos: 0 }
    }

    fn skipWhitespace(&mut self) {
        while self.pos < self.src.len {
            match self.src[self.pos] {
                ' ' | '\t' | '\n' | '\r' => self.pos += 1,
                _ => break,
            }
        }
    }

    pub fn nextToken(&mut self) -> JsonToken {
        self.skipWhitespace()
        if self.pos >= self.src.len {
            return JsonToken::Eof
        }
        var ch = self.src[self.pos]
        self.pos += 1
        return match ch {
            '{' => JsonToken::LBrace,
            '}' => JsonToken::RBrace,
            '[' => JsonToken::LBracket,
            ']' => JsonToken::RBracket,
            ':' => JsonToken::Colon,
            ',' => JsonToken::Comma,
            _ => JsonToken::Null,
        }
    }
}
