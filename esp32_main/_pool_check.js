const fs = require('fs');
const s = fs.readFileSync('C:/esp32_test/mcjs_client/1.8.8/classes.js', 'utf8');
// 字符串池提取（复用 eval 法）
const m = s.match(/\$rt_stringPool\(\[([\s\S]*?)\]\)/);
let pool = [];
if (m) {
  pool = eval('[' + m[1] + ']');
}
const want = ['EntityItem','SpawnObject','spawnEntity','handleSpawnObject'];
for (const w of want) {
  const hits = [];
  for (let i=0;i<pool.length;i++){ if (pool[i]===w) hits.push(i); }
  console.log(w, '->', hits.join(','));
}
