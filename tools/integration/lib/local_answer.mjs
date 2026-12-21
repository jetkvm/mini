import net from 'node:net';

// What one request on a new connection to the Mini's local address gets: the
// HTTP status, null when the Mini closed the connection without an answer, or
// 'nothing' when it did neither in time. The Mini keeps an answered
// connection open, so the status line ends the wait.
export const localAnswer = (url, timeoutMs = 5000) => new Promise(resolve => {
  const { hostname, port } = new URL(url);
  const socket = net.connect({ host: hostname, port: Number(port) || 80 });
  let received = '';
  let answered = false;
  const done = value => {
    if (answered) return;
    answered = true;
    socket.destroy();
    resolve(value);
  };
  const ended = () => done(received ? Number(received.split(' ')[1]) : null);
  socket.setTimeout(timeoutMs, () => done('nothing'));
  socket.on('connect', () => socket.write(`GET /device/status HTTP/1.1\r\nHost: ${hostname}\r\n\r\n`));
  socket.on('data', chunk => {
    received += chunk;
    if (received.includes('\r\n')) ended();
  });
  socket.on('error', ended);
  socket.on('close', ended);
});
