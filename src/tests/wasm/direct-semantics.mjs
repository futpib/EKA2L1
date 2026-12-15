// Run after resource-semantic-build.py --wasm --direct. This uses the real
// interpreter, with a sparse address space and a deterministic timer bound.
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

const fixture = pathToFileURL(path.resolve(process.argv[2], 'fixture.mjs'));
const m = await (await import(fixture)).default({print(){}, printErr(){}});
const base = 0x70000000, quantum = 4840, abi = 'original-thumb-entry-boundary-symbol-v1';
const w = new Uint32Array(m.HEAPU8.buffer);

function voiceKernel(env){
    // Keep the source and destination unaligned to vector boundaries.
    // Verify the clamp direction used for charging the voice backedge.
    const address=m._ref_map(0x300000,0x4000,3);
    const src=new Int8Array(w.buffer,address,5000);
    const dest=new Int16Array(w.buffer,address+8192,2056);
    let seed=45,frames=0,clipped=0;
    const next=()=>seed=(Math.imul(seed,1664525)+1013904223)>>>0;
    for(let i=0;i<1000;i++){
        const count=8*(1+(next()>>>13)%256);
        const gain=[0,1,2,7,19,127,254,255,256,(next()>>>13)%257][i%10];
        const phase=i%3===0?65535:i%5===4?0:next()&65535;
        const step=[0,1,16383,16384,65535,65536,65537,131071,131072,(next()>>>13)%131073][Math.floor(i/10)%10];
        const length=1+((phase+(count-1)*step)>>>16);
        if(length<16)continue;
        const at=i%7,from=i%23;
        for(let j=0;j<length;j++)src[from+j]=next()>>>24;
        for(let j=0;j<count;j++)dest[at+j]=next()>>>16;
        const expected=dest.slice();
        let clips=0;
        for(let j=0;j<count;j++){
            const sum=expected[at+j]+gain*src[from+((phase+j*step)>>>16)];
            if(sum>32767)clips++;
            expected[at+j]=Math.max(-32768,Math.min(sum,32767));
        }
        assert.equal(env.mixS8(address+from,length,address+8192+2*at,phase,step,gain,count),clips);
        assert.deepEqual(dest,expected);
        frames+=count;
        clipped+=clips;
    }
    assert(frames>700000&&clipped>0);
    const saved=dest.slice();
    for(const [length,phase,step,gain,count] of [
        [15,0,65536,12,8],[16,0,65536,12,24],[64,0,131073,0,8],
        [64,0,1,257,8],[64,0,1,2,9],[64,65536,1,2,8],[64,0,1,2,2056],
    ]){
        assert.equal(env.mixS8(address,length,address+8192,phase,step,gain,count),-1);
        assert.deepEqual(dest,saved);
    }
    return frames;
}

function linearVoiceKernel(env){
    const p=m._ref_map(0x400000,0x8000,3);
    const src=new Int8Array(w.buffer,p+7,16384);
    const dest=new Int16Array(w.buffer,p+0x4012,4100);
    let seed=8191,frames=0,positive=0,negative=0;
    const next=()=>seed=(Math.imul(seed,1664525)+1013904223)>>>0;
    for(let i=0;i<src.length;i++)src[i]=next()>>>20;
    for(let run=0;run<480;run++){
        const count=run%7===0?4096:(next()>>>14)%4097;
        const phase=[4095,0,next()&4095][run%3];
        const step=[4096,0,61440,1,7056,324,1296,4095,next()%61441][run%9];
        const gain=[256,-256,1000,0x80000000,0,1,17,255,257,next()][run%10];
        const mix=+(run%3!==1),remaining=run%9===1?2:src.length-1;
        const length=run%8===1?202:src.length;
        const budget=run%5===0?0xffffffff:next()%206000;
        for(let i=0;i<dest.length;i++)dest[i]=next()>>>16;
        const before=src.slice(),expected=dest.slice();
        let spent=0,j=0,clip=0;
        for(;j<count;j++){
            const pos=phase+j*step,index=pos>>>12;
            if(index+1>=length||((pos+step)>>>12)>=remaining)break;
            const sample=src[index]+(((src[index+1]-src[index])*(pos&4095))>>12);
            let value=Math.imul(sample,gain),price=mix?46:37;
            if(mix){
                value=(value+expected[j+1])|0;
                if(value>32767){value=32767;price+=4;}
                else if(value< -32768){value=-32768;price+=7;}
            }
            if(spent+price>budget)break;
            positive+=price===50;negative+=price===53;clip+=price>46;
            expected[j+1]=value;
            spent+=price;
        }
        const result=env.mixLinearS8(src.byteOffset,length,dest.byteOffset+2,count,remaining,phase,step,gain,mix,budget);
        assert.equal(result,(spent*8192+clip)*8192+j);
        assert.deepEqual(dest,expected);
        assert.deepEqual(src,before);
        frames+=j;
    }
    // Stop immediately before, on and after a group with alternating clips.
    for(const count of [7,8,9,16]){
        for(const extra of [-1,0,1]){
            for(let i=0;i<=16;i++){
                src[i]=i%2?-128:127;
                dest[i]=i%2?-32760:32760;
            }
            const expected=dest.slice(),price=50*4+53*4;
            const done=Math.min(count,extra<0?7:8),spent=done===7?price-53:price;
            for(let i=0;i<done;i++)expected[i]=i%2?-32768:32767;
            const result=env.mixLinearS8(src.byteOffset,17,dest.byteOffset,count,17,0,4096,256,1,price+extra);
            assert.equal(result,(spent*8192+done)*8192+done);
            assert.deepEqual(dest,expected);
        }
    }
    // Thirty-two interpolated samples just fit at step 1849 and the
    // maximum phase. Cross every group boundary and both clamp directions.
    for(const step of [0,1296,1849,1850])for(const n of [31,32,33,63,64,65]){
        for(const extra of [-1,0,1])for(const fill of [-128,127]){
            const budget=(n&~31)*53+extra,limit=step===1849&&n===32?16:32;
            const gain=256,price=fill<0?53:50;
            src.fill(fill,0,limit);dest.fill(fill<0?-32766:32766);
            const expected=dest.slice();
            const done=Math.max(0,Math.min(n,Math.floor(budget/price)));
            expected.fill(fill<0?-32768:32767,1,1+done);
            const result=env.mixLinearS8(src.byteOffset,limit,dest.byteOffset+2,n,limit,4095,step,gain,1,Math.max(0,budget));
            assert.equal(result,(done*price*8192+done)*8192+done);
            assert.deepEqual(dest,expected);
        }
    }
    const before=dest.slice();
    for(const [count,length,phase,step,budget] of [
        [4097,100,0,1,100],[8,1,0,1,100],[8,100,4096,1,100],[8,100,0,61441,100],[8,100,0,4096,45],
    ]){
        assert.equal(env.mixLinearS8(src.byteOffset,length,dest.byteOffset,count,length,phase,step,256,1,budget),0);
        assert.deepEqual(dest,before);
    }
    assert(frames>100000&&positive&&negative);
    return frames;
}

function projectionKernel(env){
    // Include input, output and sentinel words in the comparison. A
    // rejected span must not alter any byte of the caller's scratch.
    const p=m._ref_map(0x4a0000,0x1000,3);
    const data=new Uint32Array(w.buffer,p+4,104);
    const ptr=i=>data.byteOffset+i*4;
    const run=()=>env.projectAffineQ12(...[0,12,24,29,44,59,74,89].map(ptr));
    let seed=991;
    const random=()=>seed=(Math.imul(seed,1664525)+1013904223)>>>0;
    for(let trial=0;trial<1024;trial++){
        for(let i=0;i<data.length;i++)data[i]=random();
        for(let i=0;i<9;i++){
            data[i]=trial%3===0?i%4===0?4096:0:(random()&65535)-32768;
            data[12+i]=(random()&16383)-8192;
        }
        for(let k=0;k<3;k++){
            data[9+k]=data[21+k]+(random()&65535)-32768;
            data[24+k]=(random()&2097151)-1048576;
        }
        if(trial%11===1){
            data[9]=data[21]-32768;data[10]=data[22]+32767;
            data[12]=-8192;data[13]=8191;data[24]=-1048576;data[25]=1048575;
        }
        const expected=data.slice();
        for(let col=0;col<12;col+=3){
            const point=col===9,shift=point?8:10;
            for(let k=0;k<3;k++)expected[29+col+k]=data[col+k]-(point?data[21+k]:0);
            for(let row=0;row<3;row++){
                let sum=0;
                for(let k=0;k<3;k++)sum+=(expected[29+col+k]|0)*(data[12+row*3+k]|0);
                const value=Math.floor(sum/(point?16:4));
                const clip=Math.floor(value*(data[24+(row+1)%3]|0)/64);
                const i=col+row;
                expected[44+i]=value;expected[59+i]=clip;
                expected[74+i]=value>>shift;expected[89+i]=clip>>shift;
            }
        }
        assert.equal(run(),1);
        assert.deepEqual(data,expected);
    }
    for(const [offset,n,limit] of [[0,9,32768],[9,3,32768],[12,9,8192],[24,3,1048576]]){
        for(let i=0;i<n;i++)for(const v of [-limit-1,limit]){
            data.fill(0);data.fill(0x12345678,27);
            data[offset+i]=v;
            const before=data.slice();
            assert.equal(run(),0);assert.deepEqual(data,before);
        }
    }
}

function transformKernels(env){
    const p=m._ref_map(0x480000,0x4000,3);
    const a=new Uint32Array(w.buffer,p,12),b=new Uint32Array(w.buffer,p+48,12);
    const out=new Uint32Array(w.buffer,p+96,12),src=new Int16Array(w.buffer,p+146,16);
    const rot=new Uint32Array(w.buffer,p+180,12),pos=new Uint32Array(w.buffer,p+228,3);
    const result=new Uint32Array(w.buffer,env.numericWork,45);
    const point=(i,x,y,z,t)=>(Math.imul(a[i],x)+Math.imul(a[i+3],y)+Math.imul(a[i+6],z)>>12)+(t?a[i+9]:0)>>>0;
    let seed=71;
    const rand=()=>seed=(Math.imul(seed,1664525)+1013904223)>>>0;
    for(let j=0;j<500;j++){
        for(let i=0;i<12;i++){a[i]=rand();b[i]=rand();src[i]=rand();}
        env.multiplyAffineQ12(out.byteOffset,a.byteOffset,b.byteOffset);
        for(let i=0;i<12;i+=3)for(let row=0;row<3;row++)
            assert.equal(out[i+row],point(row,b[i],b[i+1],b[i+2],i===9));
        env.composePoseQ12(rot.byteOffset,out.byteOffset,pos.byteOffset,a.byteOffset,src.byteOffset,src.byteOffset+8);
        const [q,x,y,z]=src;
        const mul=(l,r)=>(l*r>>12)*2;
        const xx=mul(x,x),yy=mul(y,y),zz=mul(z,z);
        assert.deepEqual(rot,Uint32Array.of(4096-yy-zz,mul(x,y)+mul(q,z),mul(x,z)-mul(q,y),
            mul(x,y)-mul(q,z),4096-xx-zz,mul(y,z)+mul(q,x),mul(x,z)+mul(q,y),mul(y,z)-mul(q,x),4096-xx-yy,0,0,0));
        for(let i=0;i<12;i+=3)for(let row=0;row<3;row++)
            assert.equal(out[i+row],point(row,rot[i],rot[i+1],rot[i+2],i===9));
        for(let row=0;row<3;row++)assert.equal(pos[row],point(row,src[4],src[5],src[6],true));
    }
    // A short, unaligned input and full-width coefficients exercise the
    // low half of each weighted product and arithmetic right shifts.
    a.set([0xffffffff,0,0,0,4096,0,0,0,4096,2,0,0]);
    b.set([4096,0,0,0,4096,0,0,0,4096,0,0,0]);
    const xyz=new Int16Array(w.buffer,p+4096,2048);
    const batch=(stride,offset=0,guard=0)=>env.skinPositionsQ12(env.numericWork,src.byteOffset,
        a.byteOffset,b.byteOffset,offset,stride,2,guard,160);
    src.set([0xc002,-32768,-11,13,7,8,-21,0x4040,900,0,1,2,3,4,5,0x1f13]);
    result.fill(0);xyz.fill(-12);
    assert.equal(batch(16),0);
    result[20]=xyz.byteOffset;
    assert.equal(batch(16,0,xyz.byteOffset+14),0);
    assert.equal(batch(16,4080),0);
    assert.equal(batch(16),1);
    assert.deepEqual([...xyz.subarray(5,10)],[-12,8,-2,-5,-12]);
    assert.equal(result[17],0);
    result[21]=p+8192;
    assert.equal(batch(16),2);
    assert.equal(result[17],1);
    assert.equal(result[10],result[12]);
    assert.equal(batch(10),2);
    assert.deepEqual([...xyz.subarray(6,9)],[10,-11,13]);
    const index=src.byteOffset>>>2;
    for(let j=0;j<7;j++){result[2*j]=index+j;result[2*j+1]=w[index+j];}
    assert.equal(env.unchangedWords(14),1);
    for(let j=0;j<7;j++){
        w[index+j]^=1;
        assert.equal(env.unchangedWords(14),0);
        w[index+j]^=1;
    }
    result[0]=0xffffffff;
    for(const n of [0,1,2,16386])assert.equal(env.unchangedWords(n),0);

    // Include full groups, a partial tail, invalid addresses and
    // mutations at the first and last words of each group.
    const pairs=new Uint32Array(w.buffer,env.numericWork,16384);
    for(let i=0;i<pairs.length;i+=2){
        pairs[i]=index+i%64;
        pairs[i+1]=w[pairs[i]];
    }
    for(const n of [46,48,50,94,96,110,16384]){
        assert.equal(env.unchangedWords(n),1);
        for(const i of [0,2,44,46,48,92,94,n-2]){
            if(i>=n)continue;
            const saved=pairs[i];
            pairs[i+1]^=1;
            assert.equal(env.unchangedWords(n),0);
            pairs[i+1]^=1;
            for(const bad of [0,w.length,w.length*2,0xffffffff]){
                pairs[i]=bad;
                assert.equal(env.unchangedWords(n),0);
            }
            pairs[i]=saved;
        }
    }
    // Every index is valid even when their combined upper bound
    // reaches the first invalid index.
    pairs.set([w.length-1,w[w.length-1],2,w[2]]);
    assert.equal(env.unchangedWords(48),1);
}

function adpcmKernel(env){
    const p=m._ref_map(0x490000,0x1000,3);
    const table=new Uint32Array(w.buffer,p,728),input=new Uint8Array(w.buffer,p+2912,2);
    const dest=new Int16Array(w.buffer,p+2914,10),result=new Uint32Array(w.buffer,env.numericWork,10);
    function render(mix,step,limit,capacity=10){
        return env.decodeAdpcmPairs(env.numericWork,input.byteOffset,dest.byteOffset,p,2,mix,step,0,256,0,1000,limit,capacity);
    }
    input.set([0x91,0x91]);table.fill(0);table[17]=400;
    dest.fill(73);
    assert.equal(render(0,4096,91),0);
    assert.equal(render(0,4096,200,1),0);
    assert.equal(render(0,0,200),0);
    assert(dest.every(v=>v===73));
    assert.equal(render(0,4096,92),78);
    assert.deepEqual([...dest.subarray(0,3)],[1400,1000,73]);
    assert.deepEqual([...result],[1,2,1400,1000,0,0,0,1000,0,9]);
    assert.equal(render(0,2048,300),196);
    assert.deepEqual([...dest],[1200,1400,1200,1000,1200,1400,1200,1000,73,73]);
    dest.set([32700,-32700,0,0]);
    assert.equal(render(1,4096,121),98);
    assert.deepEqual([...dest.subarray(0,4)],[32767,-31700,0,0]);
    table[1]=0xffffffff;
    assert.equal(render(0,4096,300),148);
    assert.equal(result[4],0);
}

function meshKernels(env){
    const p=m._ref_map(0x410000,0x20000,3);
    const faces=new Uint32Array(w.buffer,p+4,7*64);
    const halves=new Uint16Array(w.buffer,faces.byteOffset,faces.length*2);
    const pairs=new Uint16Array(w.buffer,p+2050,1024);
    const xyz=new Uint16Array(w.buffer,p+8194,3*512);
    const colors=new Uint32Array(w.buffer,p+12292,512);
    const positions=new Uint16Array(w.buffer,p+16384,3*384+2);
    const rgba=new Uint32Array(w.buffer,p+20480,386);
    const uv=new Uint32Array(w.buffer,p+24576,386);
    let seed=17,total=0;
    const next=()=>seed=(Math.imul(seed,1664525)+1013904223)>>>0;
    for(const v of [xyz,colors])for(let i=0;i<v.length;i++)v[i]=next()>>>5;
    for(let i=0;i<pairs.length;i++)pairs[i]=next()>>>23;
    const tri=[0,2,1],quad=[0,2,3,3,1,0];
    for(let round=0;round<300;round++){
        const count=round%4===0?64:1+next()%120,cap=Math.min(64,count);
        const budget=round%3===0?65535:round<6?180:next()%20000;
        positions.fill(0x3333);rgba.fill(0xa5);uv.fill(0xcc);
        const pos=positions.slice(),tints=rgba.slice(),coords=uv.slice();
        let n=0,k=0,high=0,top=0,max=0,lastTri=0,lastQuad=0,cost=0;
        for(let i=0;i<cap;i++){
            const index=i*7;
            faces[index]=round%9===0?10:round%9===1?8:8|((next()>>>20)&2);
            if(round%5===4&&i===11)faces[index]|=1;
            for(let j=0;j<4;j++){
                halves[index*2+j+2]=next()>>>23;
                faces[index+j+3]=next();
            }
        }
        for(;n<cap;n++){
            const flags=faces[7*n],isQuad=flags&2;
            if((flags&9)!==8)break;
            const price=(isQuad?338:181)-(n+1===count);
            if(cost+price>budget)break;
            cost+=price;
            if(isQuad)lastQuad=k+1;else lastTri=n+1;
            for(const corner of isQuad?quad:tri){
                const key=halves[n*14+corner+2],a=pairs[key*2],b=pairs[key*2+1];
                max=Math.max(max,key);top=Math.max(top,a);high=Math.max(high,b);
                pos.set(xyz.subarray(a*3,a*3+3),k*3+1);
                tints[k+1]=colors[b];
                coords[k+1]=faces[n*7+3+[1,0,2,3][corner]];
                k++;
            }
        }
        const desc=env.indexedFacePrefix(faces.byteOffset,cap,count,budget);
        assert.equal(desc,max|(k<<16)|(n<<25));
        if(!n)continue;
        assert.equal(181*n+157*(k/3-n)-(n===count),cost);
        assert.equal(env.indexedFaceBounds(faces.byteOffset,n,pairs.byteOffset),top|(high<<16));
        assert.equal(env.expandIndexedFaces(faces.byteOffset,n,pairs.byteOffset,xyz.byteOffset,colors.byteOffset,
            positions.byteOffset+2,rgba.byteOffset+4,uv.byteOffset+4),lastTri|(lastQuad<<8));
        assert.deepEqual(positions,pos);
        assert.deepEqual(rgba,tints);
        assert.deepEqual(uv,coords);
        total+=k;
    }
    assert(total>10000);
    faces[0]=8;halves[2]=65535;
    assert.equal(env.indexedFacePrefix(faces.byteOffset,1,1,179),0);
    assert.equal(env.indexedFacePrefix(faces.byteOffset,1,1,180),65535|(3<<16)|(1<<25));
    assert.equal(env.indexedFacePrefix(faces.byteOffset,65,65,65535),0);
    assert.equal(env.indexedFacePrefix(faces.byteOffset,2,1,65535),0);
    // The unused corner of a triangle must not grow the pair span.
    // Both packed maxima are unsigned, even at an unaligned pair base.
    faces[0]=8;
    halves[2]=0;halves[3]=2;halves[4]=1;halves[5]=65535;
    pairs.set([0,0,1,65534,65535,4]);
    assert.equal(env.indexedFacePrefix(faces.byteOffset,1,1,180),2|(3<<16)|(1<<25));
    assert.equal(env.indexedFaceBounds(faces.byteOffset,1,pairs.byteOffset)>>>0,0xfffeffff);
    assert.equal(env.indexedFacePrefix(faces.byteOffset,1,1,179),0);
    return total;
}

function pixelKernels(env){
    // Exercise the native vector bodies, scalar tails and untouched padding.
    const p = m._ref_map(0x200000,0x70000,3);
    const pixels = new Uint16Array(w.buffer,p,65536);
    const rgba = new Uint32Array(w.buffer,p+0x20000,65537);
    for(let i=0;i<65536;i++)pixels[i]=i;
    for(const length of [0,1,7,8,9,31,32,33,65535,65536]){
        rgba.fill(0xffffffff);
        env.expand(p,p+0x20000,length);
        for(let i=0;i<length;i++){
            const red=i&31,green=(i>>>6)&31,blue=i>>>11;
            assert.equal(rgba[i],(red<<3)|(green<<11)|(blue<<19));
        }
        assert.equal(rgba[length],0xffffffff);
    }
    for(const [width,rows,input,output] of [[1,1,1,2],[7,3,11,9],[16,4,18,18],[47,25,49,77],[240,250,256,244]]){
        rgba.fill(0xffffffff);
        env.expandRows(p,p+0x20000,width,rows,input,output);
        for(let y=0;y<rows;y++){
            for(let x=0;x<output;x++){
                const i=y*input+x;
                const value=((i&31)<<3)|(((i>>>6)&31)<<11)|((i>>>11)<<19);
                assert.equal(rgba[y*output+x],x<width?value:0xffffffff);
            }
        }
        assert.equal(rgba[rows*output],0xffffffff);
    }
    const src=new Uint16Array(w.buffer,env.strip,2048);
    assert.equal(env.weighted,true);
    let blends=0;
    for(const mask of [0,1,2,0x80000000,0xa1020481,0xffffffff]){
        for(const mode of [1,2,3,4,5])for(const black of [0,0x80000015,0xffffffff]){
            for(let i=0;i<2048;i++){
                src[i]=i%11 ? (i*953)&0xffdf : 32;
                pixels[i]=(i*31+mode*7193)&65535;
            }
            const expected=pixels.slice(0,2049);
            let offset=0;
            for(let block=0;block<32;block++){
                if(!(mask&(1<<block)))continue;
                for(let i=0;i<64;i++){
                    const index=block*8+(i&7)+(i>>>3)*256;
                    // The mask is indexed by destination column. Source
                    // blocks are tightly packed, even for sparse masks.
                    if(black&(1<<block))src[offset]=i%3?0:32;
                    const left=expected[index],right=src[offset++];
                    if(right===32)continue;
                    let result=0;
                    for(const shift of [0,6,11]){
                        const x=(left>>>shift)&31,y=(right>>>shift)&31;
                        const value=mode===1?(x+3*y)>>2:mode===2?(x+y)>>1:mode===3?(3*x+y)>>2
                            :mode===4?Math.min(31,x+y):Math.max(0,x-y);
                        result|=value<<shift;
                    }
                    expected[index]=result;
                    blends++;
                }
            }
            env.blend(p,mask,mode,black);
            assert.deepEqual(pixels.subarray(0,2049),expected);
        }
    }
    return blends;
}

// Exercise PUSH and POP with both callbacks and a warm TLB. End the save
// before, at and across the page boundary. Return to both ARM and Thumb.
for (const cached of [0,1]) for (const mask of [0x10,0x1f0,0xfff,0x125])
for (const link of [-1,0,1]) for (const sp of [0x1ffc,0x2000,0x2004]) {
    m._ref_create();
    try {
        const code = m._ref_map(base,4096,5) >>> 2;
        const data = m._ref_map(0x1000,8192,3) >>> 2;
        w.set([0xe92d0000|mask|(link<0?0:0x4000),0xe8bd0000|mask|(link<0?0:0x8000),0xeafffffe],code);
        const regs = Array.from({length:12},(_,i)=>i).filter(i=>mask&(1<<i));
        const values = regs.map(i=>0xfedc1000+i);
        regs.forEach((r,i)=>m._ref_register(r,values[i]));
        if(link>=0)values.push(base+0x100+link);
        m._ref_register(13,sp);
        m._ref_register(14,base+0x100+link);
        m._ref_register(15,base);
        m._ref_enable_tlb(cached);
        const first = sp-values.length*4, offset = data+(first-0x1000)/4;
        const state = () => JSON.parse(m.UTF8ToString(m._ref_snapshot()));
        assert.equal(m._ref_run(1),1);
        assert.equal(state().Reg[13],first);
        assert.deepEqual(Array.from(w.subarray(offset,offset+values.length)),values);
        assert.equal(w[offset-1],0);
        assert.equal(w[offset+values.length],0);
        for(const r of regs)m._ref_register(r,0);
        m._ref_register(14,0);
        assert.equal(m._ref_run(1),1);
        const after = state();
        assert.equal(after.Reg[13],sp);
        assert.equal(after.Reg[14],0);
        assert.equal(after.Reg[15],base+(link<0?8:0x100));
        assert.equal(after.TFlag,+(link===1));
        assert.deepEqual(regs.map(r=>after.Reg[r]),values.slice(0,regs.length));
        assert.equal(m._ref_events_size(),cached?0:2*values.length*17);
    } finally {
        m._ref_destroy();
    }
}

// Transfer a sparse list across a page boundary. Both addressing
// modes must visit the lowest register first, including on writeback.
m._ref_create();
try {
    const code = m._ref_map(base,4096,5) >>> 2;
    const data = m._ref_map(0x1000,8192,3) >>> 2;
    w.set([0xe92c4021,0xe8bc4021,0xeafffffe],code);
    const regs = [0,5,14], values = [123,456,789];
    regs.forEach((r,i)=>m._ref_register(r,values[i]));
    m._ref_register(12,0x2008);
    m._ref_register(15,base);
    const registers = () => JSON.parse(m.UTF8ToString(m._ref_snapshot())).Reg;
    assert.equal(m._ref_run(1),1);
    assert.equal(registers()[12],0x1ffc);
    assert.deepEqual(Array.from(w.subarray(data+1023,data+1026)),values);
    for(const r of regs)m._ref_register(r,0);
    assert.equal(m._ref_run(1),1);
    const after = registers();
    assert.equal(after[12],0x2008);
    assert.deepEqual(regs.map(r=>after[r]),values);
    assert.equal(m._ref_events_size(),6*17);
    const trace = new DataView(w.buffer,m._ref_events(),6*17);
    for(let i=0;i<6;i++){
        assert.equal(trace.getUint8(i*17),+(i<3));
        assert.equal(trace.getUint32(i*17+1,true),0x1ffc+(i%3)*4);
    }
} finally {
    m._ref_destroy();
}

m._ref_create();
try {
    const code = m._ref_map(base,8192,5) >>> 2, data = m._ref_map(0x1000,4096,3);
    const cpu = m._ref_state();
    // ADD r0,r0,#1 then B back to the ADD. The exit instruction is BX lr.
    w.set([0xe2800001,0xeafffffd,0xe12fff1e,0xe7fe46c0],code);
    w[code+1024] = 0xe1a00000;
    const words = Array.from(w.subarray(code,code+4));
    const row = {pc:base, asid:1, words:[words[0]], starts:Uint8Array.of(2,0,0,0),
        sources:[{pc:base,words},{pc:base+4096,words:[w[code+1024]]}]};
    let env, hits, action;
    const bind = (entries=[row]) => {
        hits = 0;
        m.semanticFactory = api => {
            env = api;
            return {abi,entries:entries.map(item=>({...item,execute(...args){
                assert.equal(args[3],item.asid);
                hits++;
                return action(...args);
            }}))};
        };
        return m._ref_bind(1);
    };
    const snapshot = () => JSON.parse(m.UTF8ToString(m._ref_snapshot()));
    function seed(pc=base){
        m._ref_irq(0);
        m._ref_asid(1);
        m._ref_cpsr(pc&2 ? 0x30 : 0x10);
        w[(cpu+env.geometry[7])>>>2] = +(!!(pc&2));
        m._ref_register(0,0);
        m._ref_register(15,pc);
        m._ref_clear_code();
    }
    const thumb = {pc:base+14,asid:1,thumb:true,words:[0xe7fe],sources:[{pc:base+12,words:[words[3]]}]};
    // Start in the final word of a page. Both the ARM and Thumb entry
    // are on the following page, away from the start of the program.
    const crossPage = {
        asid:1,pc:base+4092,words:[w[code+1023]],
        sources:[{pc:base+4092,words:[w[code+1023],w[code+1024]]}],
        starts:Uint8Array.of(0,1),thumbStarts:Uint8Array.of(0,0,0,1)
    };
    assert.equal(bind([crossPage]),1,m.__semanticError);
    // Keep both pages of the program, but skip unrelated code 32 MiB
    // away before querying the ARM and Thumb instruction tables.
    for(const pc of [base+4092,base+4096,base+4098]){
        assert.equal(m._ref_may_dispatch(1,pc),1);
        assert.equal(m._ref_may_dispatch(2,pc),0);
        assert.equal(m._ref_may_dispatch(1,pc+0x02000000),0);
    }
    action = (owner,budget)=>budget;
    seed(base+4096);
    assert.equal(m._ref_run(1),1);
    assert.equal(hits,1);
    seed(base+4098);
    assert.equal(m._ref_run(1),1);
    assert.equal(hits,2);

    // All the records collide in the dispatch table. Reach the last one
    // through its own address space, then miss at the end of the chain.
    const services = Array.from({length:33},(_,i)=>({...row,starts:undefined,asid:i+1}));
    assert.equal(bind(services.slice(0,32)),32,m.__semanticError);
    action = (owner,budget,generation,space) => {
        assert.equal(space,32);
        return budget;
    };
    seed();
    m._ref_asid(32);
    assert.equal(m._ref_run(2),2);
    assert.equal(hits,1);
    assert.equal(snapshot().Reg[0],0);
    m._ref_asid(33);
    assert.equal(m._ref_run(2),2);
    assert.equal(hits,1);
    assert.equal(snapshot().Reg[0],1);
    assert.equal(bind(services),-1);
    assert.match(m.__semanticError,/Invalid semantic factory/);
    seed();
    assert.equal(m._guard_run(2,0),0);

    // Two address spaces can select different entries in the same
    // code. Changing an out-of-line source only invalidates its owner.
    const graphics = {...row,asid:2,starts:Uint8Array.of(0,1,0,0),sources:row.sources.slice(0,1)};
    assert.equal(bind([row,graphics]),2,m.__semanticError);
    const calls = [];
    action = (owner,budget,generation,space) => {
        calls.push(space);
        return budget;
    };
    seed();
    assert.equal(m._guard_run(2,0),2);
    m._ref_asid(2);
    assert.equal(m._guard_run(2,0),0);
    assert.equal(m._guard_run(2,1),0);
    m._ref_register(15,base+4);
    assert.equal(m._guard_run(2,1),2);
    assert.equal(m._guard_run(2,0),0);
    m._ref_asid(1);
    assert.equal(m._guard_run(2,1),0);
    w[code+1024]^=1;
    seed();
    assert.equal(m._guard_run(2,0),0);
    m._ref_asid(2);
    m._ref_register(15,base+4);
    assert.equal(m._guard_run(2,1),2);
    w[code+1024]^=1;
    w[code+1]^=1;
    m._ref_generation();
    assert.equal(m._guard_run(2,1),0);
    w[code+1]^=1;
    m._ref_clear_code();
    assert.equal(m._ref_run(2),2);
    assert.deepEqual(calls,[1,2,2,2]);
    const shifted = {asid:2,pc:base+4,words:[words[1]],sources:[row.sources[0]]};
    const other = {asid:2,pc:base+4,mappedCode:{bytes:4,sha256:'0'.repeat(64)}};
    const sameSpace = {...shifted,asid:1,starts:Uint8Array.of(1),sources:[{pc:base+4,words:[words[1]]}]};
    for(const invalid of [[row,graphics,{...row,asid:3}],[row,sameSpace],
        [graphics,shifted],[shifted,graphics],[graphics,other],[other,graphics]]){
        assert.equal(bind(invalid),-1);
        assert.match(m.__semanticError,/registration refused/);
    }
    seed();
    assert.equal(m._guard_run(2,1),0);

    // A mixed-mode program dispatches on halfwords only in Thumb mode.
    // Two disjoint ranges in the same process keep separate proofs.
    const mixed = {...row,thumbStarts:Uint8Array.of(0,0,0,0,0,0,2,1),sources:row.sources.slice(0,1)};
    const second = {asid:1,pc:base+4096,words:[w[code+1024]],sources:[row.sources[1]],
        starts:Uint8Array.of(1),thumbStarts:Uint8Array.of(0,1)};
    for(const invalid of [
        [{...mixed,thumbStarts:[1]}], [{...mixed,thumbStarts:new Uint8Array(7)}],
        [{...mixed,thumbStarts:Uint8Array.of(0,0,0,0,0,0,0,2)}],
        [{...mixed,starts:undefined}], [{...mixed,thumb:true}],
        [{...other,thumbStarts:new Uint8Array(2)}],
        [mixed,thumb], [thumb,mixed], [mixed,{...sameSpace,thumbStarts:new Uint8Array(2)}],
        [mixed,{...second,thumbStarts:undefined}], [mixed,second,graphics]
    ]){
        assert.equal(bind(invalid),-1);
        assert.match(m.__semanticError,/Invalid static Thumb index|registration refused/);
        assert.equal(m._guard_run(2,0),0);
    }
    assert.equal(bind([mixed,second]),2,m.__semanticError);
    assert.equal(env.copyText(cpu,base),0);
    assert(m._ref_map(base+8192,4096,5));
    m._ref_deny(base+8200,base+8204,1);
    action = (owner,budget)=>{
        for(const address of [base+1,base+8192,0x1000,0xfffff000])
            assert.equal(env.copyText(owner,address),0);
        assert.equal(env.copyText(owner+4,base),0);
        assert.equal(env.resolve(owner,base,4,0),0);
        assert.equal(env.resolve(owner,base,4,1),0);
        const page=env.copyText(owner,base);
        assert(page);
        assert.deepEqual(m.HEAPU8.subarray(page,page+4096),m.HEAPU8.subarray(code*4,code*4+4096));
        m.HEAPU8[page]^=1;
        assert.equal(w[code],words[0]);
        assert.equal(m.HEAPU8[env.copyText(owner,base)],words[0]&255);
        return budget;
    };
    seed(base+14);
    assert.equal(m._ref_run(4),4);
    assert.equal(hits,1);
    assert.equal(snapshot().TFlag,1);
    m._ref_deny(0,0,0);
    action = (owner,budget)=>budget;
    assert.equal(m._guard_run(2,1),0);
    seed(base+4098);
    assert.equal(m._guard_run(2,0),0);
    assert.equal(m._guard_run(2,1),2);
    w[code+1024]^=1;
    m._ref_generation();
    assert.equal(m._guard_run(2,1),0);
    seed(base+14);
    assert.equal(m._guard_run(2,0),2);
    w[code+1024]^=1;
    seed(base+12);
    assert.equal(m._guard_run(2,0),0);
    const mode=(cpu+env.geometry[7])>>>2;
    w[mode]=1;
    assert.equal(m._guard_run(2,0),2);
    seed(base+2);
    assert.equal(m._guard_run(2,0),0);
    seed(base+14);
    action=()=>0;
    assert.equal(m._guard_run(2,0),0);
    action=()=>{w[mode]=0;return 0;};
    assert.equal(m._guard_run(2,0)>>>0,0xffffffff);
    seed();
    action=()=>{w[mode]=2;return 1;};
    assert.equal(m._guard_run(2,0)>>>0,0xffffffff);
    seed();
    action=()=>{m._ref_register(15,base+14);w[mode]=1;return 1;};
    assert.equal(m._guard_run(2,0),1);
    action=()=>{m._ref_register(15,base+4096);w[mode]=0;return 1;};
    assert.equal(m._guard_run(2,0),1);
    assert.equal(m._guard_run(2,0),0);
    action=(_,budget)=>budget;
    assert.equal(m._guard_run(2,1),2);

    // A service supplies its own code after installation. Only this exact
    // single-page body in the selected address space may enter the helper.
    const bytes = m.HEAPU8.subarray(code*4,code*4+540);
    const sha256 = createHash('sha256').update(bytes).digest('hex');
    const mapped = {pc:base,asid:1,mappedCode:{sha256,bytes:bytes.length}};
    const badMapped = [
        [mapped,mapped], [row,mapped], [mapped,row],
        ...[{thumb:true,exits:[base+4]},{words:[words[0]]},{starts:row.starts},{sources:row.sources},{exits:[]},
            {pc:base+2},{pc:base+4092},{mappedCode:null}].map(change=>[{...mapped,...change}]),
        ...[0,-1,6,4097,0x100000000,1.5].map(bytes=>[{...mapped,mappedCode:{sha256,bytes}}]),
        ...['',sha256.slice(1),sha256+'f','z'.repeat(64),null].map(hash=>[{...mapped,mappedCode:{bytes:540,sha256:hash}}])
    ];
    for(const invalid of badMapped){
        assert.equal(bind(invalid),-1);
        seed();
        assert.equal(m._guard_run(2,0),0);
    }
    action = (owner,budget) => budget;
    assert.equal(bind([{...mapped,mappedCode:{bytes:540,sha256:'0'.repeat(64)}}]),1);
    seed();
    assert.equal(m._ref_run(2),2);
    assert.equal(snapshot().Reg[0],1);
    assert.equal(hits,0);
    bytes[0] ^= 1;
    assert.equal(bind([mapped]),1,m.__semanticError);
    seed();
    assert.equal(m._guard_run(2,0),0);
    bytes[0] ^= 1;
    assert.equal(m._guard_run(2,0),2);
    const auth = m._eka2l1_semantic_authentications();
    for(let i=0;i<bytes.length;i++){
        bytes[i] ^= 1;
        assert.equal(m._guard_run(2,0),0);
        bytes[i] ^= 1;
        assert.equal(m._guard_run(2,0),2);
    }
    assert.equal(hits,bytes.length+1);
    assert.equal(m._eka2l1_semantic_authentications(),auth);
    m._ref_generation();
    bytes[539] ^= 1;
    assert.equal(m._guard_run(2,0),0);
    bytes[539] ^= 1;
    assert.equal(m._guard_run(2,0),2);
    m._ref_asid(2);
    assert.equal(m._guard_run(2,0),0);
    seed();
    // A Thumb loop can straddle a page and depend on a second subroutine.
    // Check unaligned halfword boundaries and every byte on a warm mapping.
    const fragments = [{pc:base+4096,bytes:6},{pc:base+14,bytes:2}];
    const pieces = [4094,4095,4096,4097,4098,4099,4100,4101,14,15];
    const sample = {pc:base+4094,asid:1,thumb:true,mappedCode:{bytes:2,extra:fragments,
        sha256:createHash('sha256').update(Uint8Array.from(pieces,i=>m.HEAPU8[code*4+i])).digest('hex')}};
    for(const change of [{thumb:false},{pc:base+4095},{exits:[base+4096]},
            {mappedCode:{...sample.mappedCode,bytes:1}}, {mappedCode:{...sample.mappedCode,bytes:4}},
            {mappedCode:{...sample.mappedCode,extra:[{pc:base+63,bytes:2}]}}]){
        assert.equal(bind([{...sample,...change}]),-1);
    }
    assert.equal(bind([sample]),1,m.__semanticError);
    seed(sample.pc);
    assert.equal(m._guard_run(2,0),2);
    for(const offset of pieces){
        m.HEAPU8[code*4+offset] ^= 1;
        assert.equal(m._guard_run(2,0),0);
        m.HEAPU8[code*4+offset] ^= 1;
        assert.equal(m._guard_run(2,0),2);
    }
    w[(cpu+env.geometry[7])>>>2] = 0;
    assert.equal(m._guard_run(2,0),0);
    seed();
    // A mapped helper that reaches another routine depends on all its
    // bytes, even across pages and after successful authentication.
    const extra = [{pc:base+4096,bytes:8},{pc:base+1024,bytes:4}];
    const linked = {...mapped,mappedCode:{...mapped.mappedCode,extra,
        sha256:createHash('sha256').update(bytes).update(m.HEAPU8.subarray(code*4+4096,code*4+4104))
            .update(m.HEAPU8.subarray(code*4+1024,code*4+1028)).digest('hex')}};
    for(const invalid of [null,{},[null],[{pc:base,bytes:4}],[{pc:base+4092,bytes:8}],
            [{pc:base+4098,bytes:4}],[{pc:base+4096,bytes:0}],extra.concat(extra),Array(32).fill(extra[0])]){
        assert.equal(bind([{...mapped,mappedCode:{...mapped.mappedCode,extra:invalid}}]),-1);
    }
    assert.equal(bind([linked]),1,m.__semanticError);
    seed();
    for(const offset of [4096,4103,1024,1027,0,539]){
        assert.equal(m._guard_run(2,0),2);
        m.HEAPU8[code*4+offset] ^= 1;
        assert.equal(m._guard_run(2,0),0);
        m._ref_generation();
        assert.equal(m._guard_run(2,0),0);
        m.HEAPU8[code*4+offset] ^= 1;
    }
    assert.equal(m._guard_run(2,0),2);
    // Complete polls return to the same PC, then run the final ordinary
    // quantum. A shortened entry or a deadline too close refuses admission.
    assert.equal(env.clock(cpu,3),0);
    assert.equal(env.poll(cpu,1000,8),0);
    let credit = 0;
    action = (owner,budget) => {
        assert.equal(env.poll(owner,1000,8),0);
        assert.equal(env.clock(owner,9),0);
        const address = env.clock(owner,3);
        if (!address) return budget;
        assert.equal(budget,quantum);
        const start = address >>> 2;
        assert.deepEqual(Array.from(w.subarray(start,start+7)),[7,1,0,0x8000,484,127,3100]);
        assert.equal(env.poll(owner,0,8),0);
        assert.equal(env.poll(owner,1000,0),0);
        credit = env.poll(owner,1000,8);
        assert.equal(credit,3000);
        assert.equal(env.poll(owner,1000,8),0);
        return credit;
    };
    // A timer can fire after the resumed slice. The thread itself must
    // have a whole quantum left after the poll.
    for(const [cap,initial,timer,paid] of [
        [quantum,0,0,0], [quantum+3100,0,0,3000], [quantum+3100,quantum-1,0,0],
        [quantum*2,0,3100,3000], [quantum+3100,0,quantum*2,3000], [quantum,0,3100,0]
    ]){
        credit=0;seed();
        m._ref_mark_exclusive();
        assert.equal(m._ref_window(cap,3,7,initial,timer),(initial||quantum)+paid);
        assert.equal(credit,paid);
        // An admitted poll has returned through at least one SVC.
        assert.equal(!!m._ref_consume_exclusive(),paid===0);
    }
    // The mapped helper may read the clock even when a whole repeated
    // period will not fit. Charge both SVCs at the original slice prefix.
    assert.equal(env.sampleTime(cpu,base,3),0);
    assert.equal(env.chargeTime(cpu,10,20,30),0);
    assert.equal(env.position(cpu,0,0),0);
    for(const [initial,leading,first,second,end,limit] of [
        [1000,0,10,20,30,970],
        [1000,40,10,20,30,850],
        [50,0,20,50,75,0],
        [119,0,20,50,75,0x80000032],
        [120,0,20,50,75,0x80000032],
        [121,0,20,50,75,0],
        [145,0,20,50,75,75],
    ]){
        seed();
        let invoked=0;
        action=(owner,budget)=>{
            if(leading&&budget===initial)return leading;
            invoked++;
            assert.equal(budget,initial-leading);
            assert.equal(env.position(owner,1,0),leading+1);
            assert.equal(env.position(owner,0,1),7);
            assert.equal(env.position(owner,budget+1,0),0);
            assert.equal(env.position(owner+4,1,0),0);
            assert.equal(env.chargeTime(owner,first,second,end),0);
            assert.equal(env.sampleTime(owner,base,9),0);
            assert.equal(env.sampleTime(owner,base+4,3),0);
            assert.equal(env.sampleTime(owner+4,base,3),0);
            const address=env.sampleTime(owner,base,3)>>>2;
            assert(address);
            assert.deepEqual(Array.from(w.subarray(address,address+7)),[7,1,0,0x8000,484,127,budget]);
            assert.equal(env.window(owner),0);
            assert.equal(env.chargeTime(owner,0,second,end),0);
            assert.equal(env.chargeTime(owner,second,first,end),0);
            assert.equal(env.chargeTime(owner,first,second,second),0);
            assert.equal(env.chargeTime(owner,first,second,quantum+1),0);
            assert.equal(env.chargeTime(owner,first,second,end)>>>0,limit);
            if(limit)assert.equal(env.chargeTime(owner,first,second,end),0);
            return (limit&0x7fffffff)||budget;
        };
        assert.equal(m._ref_window(3*quantum,3,7,initial),leading+((limit&0x7fffffff)||(initial-leading)));
        assert.equal(invoked,1);
    }
    // An indexed caller needs an independently admitted mapped helper.
    // Mutating a fragment in place must invalidate even a warm sample.
    const helper={asid:1,pc:base+1024,mappedCode:{bytes:4,extra:[{pc:base+4100,bytes:4}],
        sha256:createHash('sha256').update(m.HEAPU8.subarray(code*4+1024,code*4+1028))
            .update(m.HEAPU8.subarray(code*4+4100,code*4+4104)).digest('hex')}};
    assert.equal(bind([row,helper]),2,m.__semanticError);
    seed();
    action=(owner,budget)=>{
        assert.equal(env.sampleTime(owner,helper.pc,3),0);
        return budget;
    };
    assert.equal(m._ref_window(quantum,3,7,1000),1000);
    action=(owner,budget)=>budget;
    m._ref_register(15,helper.pc);
    assert.equal(m._guard_run(2,1),2);
    m._ref_register(15,base);
    action=(owner,budget)=>{
        w[code+1025]^=1;
        assert.equal(env.sampleTime(owner,helper.pc,3),0);
        w[code+1025]^=1;
        assert(env.sampleTime(owner,helper.pc,3));
        assert.equal(env.chargeTime(owner,10,20,30),970);
        assert.equal(env.chargeTime(owner,40,50,60),880);
        return 880;
    };
    assert.equal(m._ref_window(quantum,3,7,1000),880);
    assert.equal(bind([linked]),1,m.__semanticError);
    seed();
    action = (owner,budget) => budget;
    const exits = Array.from({length:25},(_,i)=>base+4*(i+1));
    for (const bad of [exits,[base],[base+2],[base+540],[base+4104],[base+4,base+4]]) {
        assert.equal(bind([{...linked,exits:bad}]),-1);
    }
    // A checksum may span another executable page. Only a bounded
    // routine in this address space can read the isolated snapshot.
    const modulePage=base+8192;
    assert.equal(bind([linked]),1,m.__semanticError);
    seed();
    action = (owner,budget) => {
        assert.equal(env.copyText(owner,modulePage),0);
        return budget;
    };
    assert.equal(m._guard_run(2,0),2);
    assert.equal(bind([{...linked,exits:[base+8,base+4096]}]),1,m.__semanticError);
    const moduleCopy = () => {
        seed();
        let address;
        action = (owner,budget) => {
            assert.equal(env.resolve(owner,modulePage,4,0),0);
            assert.equal(env.resolve(owner,modulePage,4,1),0);
            assert.equal(env.copyText(owner,modulePage+4),0);
            assert.equal(env.copyText(owner,0x1000),0);
            address=env.copyText(owner,modulePage);
            m._ref_register(15,base+8);
            return budget;
        };
        assert.equal(m._guard_run(2,0),2);
        assert.equal(env.copyText(cpu,modulePage),0);
        return address;
    };
    m._ref_deny(modulePage+4092,modulePage+4096,1);
    assert.equal(moduleCopy(),0);
    m._ref_deny(0,0,0);
    const copy=moduleCopy();
    assert(copy);
    const saved=m.HEAPU8[copy+4095];
    m.HEAPU8[copy+4095]^=1;
    assert.equal(m.HEAPU8[moduleCopy()+4095],saved);
    for (const pc of [base+8,base+4096,base+4]) {
        seed();
        action = (owner,budget) => { m._ref_register(15,pc);return budget; };
        assert.equal(m._guard_run(2,0)>>>0,pc===base+4?0xffffffff:2);
    }
    seed();
    w[code+1024] ^= 1;
    assert.equal(m._guard_run(2,0),0);
    w[code+1024] ^= 1;
    action = (owner,budget) => budget;
    const multi = {...row,starts:undefined,sources:[{pc:base,words:Array.from(w.subarray(code,code+26))}]};
    assert.equal(bind([{...multi,exits:exits.slice(0,24)}]),1);
    const rejected = [
        [{...multi,exits}], [{...multi,exits:[base+4,base+4]}], [{...multi,exits:[base+104]}],
        [{...row,words:[0]}], [{...row,thumb:true}], [{...row,starts:[2,0,0,0]}],
        [{...row,starts:Uint8Array.of(5,0,0,0)}], [{...row,starts:Uint8Array.of(2,0)}],
        [{...row,sources:[row.sources[1]]}], [row,row], [row,{...row,starts:undefined}],
        [{...thumb,words:[0x46c0]}], [{...thumb,exits:[base+8]}], [thumb,thumb]
    ];
    for(const invalid of rejected){
        assert.equal(bind(invalid),-1);
        assert.match(m.__semanticError,/Invalid static ARM index|registration refused|Invalid semantic exits/);
        assert.equal(m._guard_run(2,0),0);
    }
    assert.equal(bind([row,thumb]),2,m.__semanticError);
    const blends=pixelKernels(env),samples=voiceKernel(env);
    const linearFrames=linearVoiceKernel(env),vertices=meshKernels(env);
    transformKernels(env);projectionKernel(env);adpcmKernel(env);
    assert.equal(env.resolve(cpu,0x1000,4,1),0);
    assert.equal(env.window(cpu),0);
    assert.equal(env.repeat(cpu,base,quantum,1,1,2),0);
    action = (owner,budget,generation,space,lo,hi,epoch) => {
        assert.equal(owner,cpu);
        assert.equal(space,1);
        assert.equal(epoch,m._ref_epoch());
        assert.equal(env.resolve(cpu,0x1000,4,1),data);
        assert.equal(env.resolve(cpu,base,4,1),0);
        return budget;
    };
    seed();
    assert.equal(m._guard_run(2,0),2);
    assert.equal(m._guard_run(2,0),2);
    assert.equal(m._eka2l1_semantic_authentications(),1);
    for(const pos of [0,1,3,1024]){
        w[code+pos] ^= 1;
        m._ref_generation();
        assert.equal(m._guard_run(2,0),0);
        w[code+pos] ^= 1;
        m._ref_clear_code();
        assert.equal(m._guard_run(2,0),2);
    }
    for(const change of [()=>m._ref_irq(1),()=>m._ref_asid(3),()=>m._ref_register(15,base+4)]){
        seed();change();
        const before=hits;
        assert.equal(m._guard_run(2,0),0);
        assert.equal(hits,before);
    }
    seed(base+14);
    assert.equal(m._ref_run(4),4);
    assert.equal(snapshot().Reg[15],base+14);
    assert.equal(snapshot().TFlag,1);
    seed();
    for(const invalid of [()=>3,()=>-1,()=>{m._ref_register(15,base+4);return 0;}]){
        action=invalid;
        assert.equal(m._guard_run(2,0)>>>0,0xffffffff);
        assert.match(m.UTF8ToString(m._guard_error()),/Invalid semantic original boundary/);
    }

    // Compare with unmodified execution both across and at the exact end
    // of a slice. An initial B changes the prefix before the first callback.
    const cases=[];
    const maximum=1<<22;
    for(const offset of [0,4])for(const cap of [0,quantum*2-1,quantum*2,quantum*4+1,quantum*256+1,maximum+quantum]){
        const limit = Math.max(quantum,Math.floor(Math.min(cap,maximum)/quantum)*quantum);
        const extras = cap > (1<<20) ? [limit-quantum-1,cap] : [0,1,2,quantum-1,quantum,quantum*2+3];
        for(const extra of extras){
            const original = Math.min(quantum+extra,limit);
            const total = Math.ceil(original/quantum)*quantum;
            m._ref_unbind();
            seed(base+offset);
            for(let i=0;i<total;i+=quantum)assert.equal(m._ref_run(quantum),quantum);
            const expected = snapshot();
            seed(base+offset);
            assert.equal(bind(),1,m.__semanticError);
            action = (owner,budget) => {
                if(hits!==1)return 0;
                const available=env.window(owner), prefix=quantum-budget;
                assert.equal(available,limit===quantum?0:limit-prefix);
                const count=original-prefix;
                m._ref_register(0,Math.ceil(count/2));
                m._ref_register(15,base+(count%2)*4);
                return count;
            };
            assert.equal(m._ref_window(cap,1,2),total);
            const actual=snapshot();
            assert.ok(hits);
            assert.deepEqual(actual.Reg,expected.Reg);
            assert.equal(actual.Cpsr,expected.Cpsr);
            cases.push([offset,cap,extra]);
        }
    }
    seed();
    assert.equal(bind(),1);
    action = (owner,budget) => {
        assert.equal(env.repeat(owner,base+4,budget,12,3,4),0);
        assert.equal(env.repeat(owner,base,budget,12,2,4),0);
        assert.equal(env.repeat(owner,base,budget,12,3,5),0);
        assert.equal(env.repeat(owner,base,budget,12,3,4),2);
        assert.equal(env.repeat(owner,base,budget,12,3,4),0);
        assert.equal(env.window(owner),0);
        return budget;
    };
    assert.equal(m._ref_window(quantum*3,3,4),quantum*3);
    // A shortened slice after an SVC can repeat only its original period.
    // It cannot use the full-slice extension for pure work.
    seed();
    action = (owner,budget) => {
        assert.equal(budget,1016);
        assert.equal(env.window(owner),0);
        assert.equal(env.repeat(owner,base,budget+1,12,3,4),0);
        assert.equal(env.repeat(owner,base,budget,12,3,4),2);
        return budget;
    };
    assert.equal(m._ref_window(1016*3,3,4,1016),1016*3);
    console.log(JSON.stringify({pass:true,windows:cases.length,rejected:rejected.length,
        mappedRejected:badMapped.length,mappedMutations:bytes.length,blends,samples,linearFrames,vertices}));
} finally {
    m._ref_unbind();
    m._ref_destroy();
}
