import std::math

/// A 2D Cartesian point.
pub struct Point {
    pub x: f64,
    pub y: f64,
}

impl Point {
    pub fn origin() -> Point {
        return Point { x: 0.0, y: 0.0 }
    }

    pub fn translate(&mut self, dx: f64, dy: f64) {
        self.x += dx
        self.y += dy
    }

    pub fn distanceSquared(&self, other: &Point) -> f64 {
        var dx = self.x - other.x
        var dy = self.y - other.y
        return dx * dx + dy * dy
    }
}

pub trait Area {
    fn area(&self) -> f64
}

pub struct Rect {
    pub min: Point,
    pub width: f64,
    pub height: f64,
}

impl Area for Rect {
    fn area(&self) -> f64 {
        return self.width * self.height
    }
}
