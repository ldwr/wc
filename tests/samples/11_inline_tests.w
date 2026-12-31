/// Maximum buffer size in bytes.
pub const MAX_BUF: usize = 4096

pub type ByteSlice = []u8
pub type Callback = fn(i64, i64) -> i64

fn addNumbers(a: i64, b: i64) -> i64 {
    return a + b
}

test "basic arithmetic and ranges" {
    var mut sum: i64 = 0
    for i in 0..10 {
        sum += i
    }
    var total = addNumbers(sum, 5)
    if total != 50 {
        return
    }
}
