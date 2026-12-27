import * as os from 'qjs:os'; import * as std from 'qjs:std';
os.Worker.parent.postMessage('topo'); std.exit(1); os.Worker.parent.postMessage('NAO');
