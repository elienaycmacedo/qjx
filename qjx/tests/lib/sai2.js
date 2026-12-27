import * as os from 'qjs:os'; import * as std from 'qjs:std';
os.setTimeout(() => std.exit(1), 5); os.Worker.parent.postMessage('espera'); await new Promise(() => {}); os.Worker.parent.postMessage('NAO');
