import * as os from 'qjs:os'; import * as std from 'qjs:std';
os.Worker.parent.postMessage('top'); std.exit(1); os.Worker.parent.postMessage('NOT');
