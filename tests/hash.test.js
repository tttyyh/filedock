// Browser hash implementation is checked against Node's independent implementation.
const fs=require("node:fs"),vm=require("node:vm"),crypto=require("node:crypto"),assert=require("node:assert/strict"),path=require("node:path");
vm.runInThisContext(fs.readFileSync(path.join(__dirname,"../web/hash.js"),"utf8"));
let count=0;
for(const size of [0,1,3,55,56,57,63,64,65,127,128,129,1000,1048576,2097169]){
  const data=crypto.randomBytes(size);
  for(const step of [1,7,63,64,65,8192,2097152]){
    const h=new FileDockSHA256();
    for(let at=0;at<data.length;at+=step)h.update(data.subarray(at,at+step));
    assert.equal(h.hex(),crypto.createHash("sha256").update(data).digest("hex"),"size="+size+" step="+step);count++;
  }
}
for(const text of ["abc","中文与 emoji 📚","\u0000"]){
  const b=Buffer.from(text);assert.equal(new FileDockSHA256().update(b).hex(),crypto.createHash("sha256").update(b).digest("hex"));count++;
}
console.log("SHA-256: "+count+" independent reference comparisons passed");
