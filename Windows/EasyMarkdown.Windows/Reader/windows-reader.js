(() => {
  const bridge = window.chrome.webview;
  const ignoredMessages = new Set(['selection', 'sourceScroll']);
  const send = (type, payload) => bridge.postMessage({type, payload});
  // Expose the bridge expected by the bundled reader scripts.
  const reader = {postMessage(message) {
    if (!ignoredMessages.has(message.type)) bridge.postMessage(message);
  }};
  window.webkit = {messageHandlers:{reader}};

  const preferences = {fontSize:16, width:800, appearance:'light', language:'zh-Hans',
    remoteImages:false, strings:{imageUnavailable:'图片无法预览，可查看支持的本地原图。'}};

  bridge.addEventListener('message', ({data:{type, payload}}) => {
    switch (type) {
      case 'render':
        try {
          window.updateDocument(payload.text, 'markdown', payload.baseUrl, preferences, payload.position);
          send('rendered', true);
        } catch {
          send('renderFailed', true);
        }
        break;
      case 'find': {
        const result = window.updateReaderSearch(payload.query, false, payload.request, payload.offset);
        send('found', {request:payload.request, count:result.count, index:result.index});
        break;
      }
      case 'heading':
        document.getElementById(payload)?.scrollIntoView();
        break;
      case 'image':
        window.completeReaderImage(payload.request, payload.result);
        break;
      case 'copy':
        window.completeCodeCopy(payload.request, payload.success);
        break;
    }
  });

  document.addEventListener('keydown', event => {
    if (event.isComposing || event.altKey || event.metaKey) return;
    let command;
    if (event.key === 'F3') command = event.shiftKey ? 'previous' : 'next';
    if (event.key === 'Escape') command = 'escape';
    if (event.ctrlKey) {
      switch (event.key.toLowerCase()) {
        case 'o': command = 'open'; break;
        case 's': command = event.shiftKey ? 'saveAs' : 'save'; break;
        case 'w': command = 'close'; break;
        case 'f': command = 'find'; break;
        case 'e': command = 'edit'; break;
      }
    }
    if (!command) return;
    event.preventDefault();
    if (!event.repeat || command === 'next' || command === 'previous') send('shortcut', command);
  });
})();
