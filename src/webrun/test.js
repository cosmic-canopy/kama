// include/kama_test.h's reports from a page (KR-747), linked into `kama test`'s program with `--js-library`: a page has no
// file for them, so its script takes each to the runner (src/webrun/pre.js), and on the page, whichever thread it is from.
// The text goes byte for byte, a character of the string for each, since a test's words need not be UTF-8.
mergeInto(LibraryManager.library, {
  kama_test_page_say__proxy: 'sync',
  kama_test_page_say__deps: ['$UTF8ToString'],
  kama_test_page_say: function(head, text, len) {
    var s = '';
    for (var i = 0; i < len; ++i) s += String.fromCharCode(HEAPU8[text + i]);
    if (Module['kamaTestSay']) Module['kamaTestSay'](UTF8ToString(head), s);
  }
});
