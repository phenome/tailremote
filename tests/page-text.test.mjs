import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import * as app from '../web/i18n.js';

const read = (path) => fs.readFileSync(new URL('../' + path, import.meta.url), 'utf8');
const assist = /<script>\n(.*?)<\/script>/s.exec(read('tailcat/page/assist/index.html'))[1];

// The page's texts and language in a browser with these languages.
function open(languages, title = 'TailRemote') {
  const page = vm.createContext({ navigator: { languages }, document: { title, getElementById() {} }, location: {}, window: { addEventListener() {} }, Document: class { get title() { return title; } } });
  vm.runInContext(read('tailcat/page/boot.js'), page);
  if (title === 'Tail Assist') vm.runInContext(assist, page);
  return vm.runInContext('({ messages, language })', page);
}
const placeholders = (text) => text.match(/\{\w+\}/g)?.sort().join() || '';

test('the page has every text in every language of the app', () => {
  const english = { ...open([]).messages };
  const other = Object.entries(open([], 'Tail Assist').messages).filter(([code, text]) => text.replaceAll('Tail Assist', 'TailRemote') !== english[code]);
  for (const language of app.SUPPORTED_LOCALES.filter((l) => l !== 'en')) {
    const { 'Tail Assist': own, ...texts } = JSON.parse(read(`tailcat/page/text/${language}.json`));
    for (const [found, expected] of [[texts, Object.entries(english)], [own, other]]) {
      assert.deepEqual(Object.keys(found).sort(), expected.map(([code]) => code).sort(), language);
      for (const [code, text] of expected) {
        assert.ok(found[code].trim(), `${language} ${code}`);
        assert.equal(placeholders(found[code].replaceAll('{product}', '')), placeholders(text), `${language} ${code}`);
        assert.equal(app.localizeError(found[code], undefined, 500), found[code], `${language} ${code}`); // the app shows some beside a file
        assert.ok(!text.includes('TailRemote') || /TailRemote|\{product\}|Tail Assist/.test(found[code]), `${language} ${code}`);
      }
    }
    assert.equal(new Set(['ended', 'expired', 'replaced', 'busy'].map((code) => texts[code]).concat(own.offline)).size, 5, language);
  }
  assert.equal(fs.readdirSync(new URL('../tailcat/page/text', import.meta.url)).length, app.SUPPORTED_LOCALES.length - 1);
});

test('the app has every text in every language, also those which only hosts before 2.5 show', async () => {
  const english = Object.fromEntries([...read('web/i18n.js').split('const packs')[0].matchAll(/^  "([^"]+)": (".*"),$/gm)].map(([, key, text]) => [key, JSON.parse(text)]));
  const older = ['panel.codec', 'panel.hdr', 'panel.automatic', 'panel.automaticCodec', 'wol.section', 'wol.offline', 'wol.wake', 'wol.sentVia', 'wol.failed', 'time.justNow', 'time.minAgo', 'time.hourAgo', 'time.dayAgo'];
  const expected = { 'panel.automaticCodec': '{codec}', 'wol.sentVia': '{host}', 'time.minAgo': '{n}', 'time.hourAgo': '{n}', 'time.dayAgo': '{n}' };
  for (const language of app.SUPPORTED_LOCALES.filter((l) => l !== 'en')) {
    const texts = JSON.parse(read(`web/i18n/${language}.json`));
    assert.deepEqual(Object.keys(texts).sort(), [...Object.keys(english), ...older].sort(), language);
    for (const key in texts) assert.equal(placeholders(texts[key]), english[key] ? placeholders(english[key]) : expected[key] || '', `${language} ${key}`);
  }
});

test('the page and the app choose the same language', () => {
  const languages = Object.getOwnPropertyDescriptor(globalThis, 'navigator');
  for (const [wanted, expected] of [
    [['pt-PT'], 'pt'], [['pt-BR', 'en-US'], 'pt'], [['es-MX'], 'es'], [['es-419'], 'es'], [['de-AT'], 'de'], [['it-CH'], 'it'], [['ru'], 'ru'], [['ko-KR'], 'ko'], [['fr-CA'], 'fr'],
    [['zh'], 'zh-Hans'], [['zh-CN'], 'zh-Hans'], [['zh-SG'], 'zh-Hans'], [['zh-TW'], 'zh-Hant'], [['zh-HK'], 'zh-Hant'], [['zh-Hant-MO'], 'zh-Hant'],
    [['zh-Hans-HK'], 'zh-Hans'], [['zh-Hans-MO'], 'zh-Hans'], [['zh-Hans-TW'], 'zh-Hans'],
    [['nl', 'pl-PL', 'ja'], 'ja'], [['en-GB', 'de'], 'en'], [['kok', 'fil'], 'en'], [['nl'], 'en'], [[], 'en'],
  ]) {
    Object.defineProperty(globalThis, 'navigator', { value: { languages: wanted }, configurable: true });
    assert.equal(app.detectBrowserLanguage(), expected, `app ${wanted}`);
    assert.equal(open(wanted).language, expected, `page ${wanted}`);
  }
  Object.defineProperty(globalThis, 'navigator', languages);
});
