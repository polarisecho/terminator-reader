const fs = require('node:fs');
const path = require('node:path');

const root = path.resolve(__dirname, '..');
const override = process.env.TERMINATOR_LOCAL_CONFIG;
const filename = path.resolve(root, override || '.local/config.json');
const config = override === '-' || (!override && !fs.existsSync(filename))
  ? {} : JSON.parse(fs.readFileSync(filename, 'utf8').replace(/^\uFEFF/, ''));
const options = config.browser_tests || {};

exports.playwright = () => require(options.playwright_module
  ? path.resolve(root, options.playwright_module) : 'playwright');

exports.cloudWebRoot = () => {
  if (!options.web_root) throw new Error('Set browser_tests.web_root in .local/config.json to run the cloud web tests.');
  return path.resolve(root, options.web_root);
};
