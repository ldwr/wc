extern "C" fn malloc(size: usize) -> *mut u8
extern "C" fn free(ptr: *mut u8)

@repr(C)
@align(16)
pub struct BumpArena {
    base: *mut u8,
    cap: usize,
    offset: usize,
}

impl BumpArena {
    pub fn create(capacity: usize) -> ?BumpArena {
        var ptr = unsafe { malloc(capacity) }
        if ptr as usize == 0 {
            return none
        }
        return BumpArena { base: ptr, cap: capacity, offset: 0 }
    }

    pub fn hashOffset(&self, salt: u64) -> u64 {
        var mixed = (self.offset as u64) *% 0x9e3779b97f4a7c15
        return (mixed +% salt) -% 1
    }

    pub fn destroy(&mut self) {
        unsafe {
            free(self.base)
        }
        self.offset = 0
    }
}
