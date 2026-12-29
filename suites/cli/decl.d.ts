// A declaration file only declares types: qjtx runs nothing from it.
export const version: string;
export function parse(text: string): Node;
export default interface Node { kind: string }
export as namespace Decl;
declare global {
  var decl: Node;
}
