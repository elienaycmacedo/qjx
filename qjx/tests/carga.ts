const soma = (a: number, b: number): number => a + b;

enum Cor { Azul = 4 }
soma(Cor.Azul, 3) as number
