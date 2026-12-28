export enum Color { Blue = 3, Green }
export const sum = <T extends number>(a: T, b: T): number => (a as number) + b;
export type Nothing = { x: 1 };
