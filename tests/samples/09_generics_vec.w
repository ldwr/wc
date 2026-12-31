import std::mem::Allocator

pub struct Vec[T] {
    data: *mut T,
    len: usize,
    cap: usize,
}

impl[T] Vec[T] {
    pub fn new() -> Vec[T] {
        return Vec[T] { data: unsafe { uninit }, len: 0, cap: 0 }
    }

    pub fn isEmpty(&self) -> bool {
        return self.len == 0
    }

    fn grow(&mut self, _alloc: &mut Allocator) -> ! {
        self.cap = if self.cap == 0 { 8 } else { self.cap * 2 }
        return ok
    }

    pub fn push(&mut self, alloc: &mut Allocator, value: T) -> ! {
        if self.len == self.cap {
            self.grow(alloc)?
        }
        unsafe {
            self.data[self.len] = value
        }
        self.len += 1
        return ok
    }
}

pub fn swap[T](a: &mut T, b: &mut T) {
    var tmp = *a
    *a = *b
    *b = tmp
}
