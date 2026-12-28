const sum = (a: number, b: number): number => a + b;

enum Color { Blue = 4 }
sum(Color.Blue, 3) as number
