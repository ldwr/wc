pub struct SecretBox {
    pub visible: i64,
    hidden: i64,
}

pub fn makeBox(v: i64) -> SecretBox {
    return SecretBox { visible: v, hidden: v + 1 }
}

pub fn doubleVal(x: i64) -> i64 {
    return x * 2
}

fn secretHelper(x: i64) -> i64 {
    return x + 1
}
