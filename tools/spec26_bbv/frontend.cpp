// SPEC2026 single-thread BBV / ChampSim tracer. Counting begins at main.
#include "pin.H"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>
using namespace std;
KNOB<string> Mode(KNOB_MODE_WRITEONCE,"pintool","mode","profile","profile or trace");
KNOB<string> Out(KNOB_MODE_WRITEONCE,"pintool","out","out","existing output directory");
KNOB<string> Regions(KNOB_MODE_WRITEONCE,"pintool","regions","","id start end (zero based, end exclusive)");
KNOB<UINT64> Interval(KNOB_MODE_WRITEONCE,"pintool","interval","100000000","BBV interval");
KNOB<UINT64> Limit(KNOB_MODE_WRITEONCE,"pintool","limit","0","smoke only instruction limit");
// This derived tool is profile-only. It permits software helper threads on one
// allocated CPU and preserves their contribution counts; never emit interleaved
// instruction traces as if they were a single architectural thread.
PIN_LOCK profile_lock;
map<THREADID,UINT64> thread_instructions;
struct Record { UINT64 ip; UINT8 branch,taken,dst[2],src[4]; UINT64 dm[2],sm[4]; };
static_assert(sizeof(Record)==64,"ChampSim record size");
struct Code { Record rec; string bytes,dis; UINT32 size; };
struct Region { string id; UINT64 start,end,written; FILE* file; };
vector<Region> regions; vector<size_t> active;
map<pair<ADDRINT,UINT32>,UINT32> blocks;
map<ADDRINT,Code*> code;
map<REG,UINT8> regmap;
map<UINT32,UINT64> counts;
ofstream bb, bl, images, dis, meta, regfile;
UINT64 total=0,base=0,inInterval=0,intervals=0;
ADDRINT mainPC=0; bool started=false,trace=false,finished=false;
Record current; UINT64 currentIndex=0; UINT32 nextreg=32; UINT32 threads=0;
VOID finish(INT32 status, VOID*) {
 if(finished){return;}finished=true;
 if(inInterval){bb<<"T";for(auto p:counts)bb<<":"<<p.first<<":"<<p.second<<" ";bb<<"\n";}
 for(auto &r:regions){if(r.file)fclose(r.file);meta<<"region\t"<<r.id<<"\t"<<r.written<<"\n";}
 meta<<"exit\t"<<status<<"\nmain_found\t"<<(mainPC!=0)<<"\nstarted\t"<<started<<"\ninstructions\t"<<total<<"\nfull_intervals\t"<<intervals<<"\ntail\t"<<inInterval<<"\nthreads\t"<<threads<<"\n";
 ofstream contributions(Out.Value()+"/thread_instructions.tsv");
 for (const auto& item:thread_instructions) contributions<<item.first<<"\t"<<item.second<<"\n";
 bb.close();bl.close();images.close();dis.close();meta.close();regfile.close();
}
VOID die(const string &s){cerr<<s<<endl;finish(97,0);PIN_ExitProcess(97);}
VOID threadStart(THREADID tid, CONTEXT*,INT32,VOID*) {
 PIN_GetLock(&profile_lock,tid+1); ++threads; PIN_ReleaseLock(&profile_lock);
}
VOID block(UINT32 id, UINT32 n, ADDRINT pc, THREADID tid) {
 PIN_GetLock(&profile_lock,tid+1);
 if(!started){if(pc!=mainPC){PIN_ReleaseLock(&profile_lock);return;}started=true;}
 thread_instructions[tid]+=n;
 base=total;
 if(trace){
  active.clear();
  for(size_t j=0;j<regions.size();j++){
   auto &r=regions[j];
   if(r.file && base>=r.end){fclose(r.file);r.file=0;}
   if(base<r.end && base+n>r.start){
    if(!r.file){r.file=fopen((Out.Value()+"/"+r.id+".champsimtrace").c_str(),"wb");if(!r.file)die("open trace failed");setvbuf(r.file,0,_IOFBF,1<<20);}
    active.push_back(j);
   }
  }
  if(base>=regions.back().end){finish(0,0);PIN_ExitProcess(0);}
 }
 UINT32 remaining=n;
 while(remaining){UINT64 take=min<UINT64>(remaining,Interval.Value()-inInterval);counts[id]+=take;inInterval+=take;total+=take;remaining-=take;
  if(inInterval==Interval.Value()) {bb<<"T";for(auto p:counts)bb<<":"<<p.first<<":"<<p.second<<" ";bb<<"\n";bb.flush();counts.clear();inInterval=0;++intervals;}
 }
 if(Limit.Value() && base>=Limit.Value()){finish(0,0);PIN_ReleaseLock(&profile_lock);PIN_ExitProcess(0);}
 PIN_ReleaseLock(&profile_lock);
}
ADDRINT enabled(UINT32 pos) {if(!started || active.empty())return 0;currentIndex=base+pos;for(auto j:active)if(currentIndex>=regions[j].start && currentIndex<regions[j].end)return 1;return 0;}
VOID beginInstruction(Code *c){current=c->rec;}
VOID branch(BOOL taken){current.taken=taken;}
VOID mem(UINT32 slot,BOOL write,ADDRINT addr){if(write){if(slot<2)current.dm[slot]=addr;}else if(slot<4)current.sm[slot]=addr;}
VOID emit(){for(auto j:active){auto &r=regions[j];if(currentIndex>=r.start && currentIndex<r.end){if(fwrite(&current,64,1,r.file)!=1)die("trace write failed");++r.written;}}}
UINT8 regnum(REG r){r=REG_FullRegName(r);if(!REG_valid(r))return 0;if(r==REG_STACK_PTR)return 6;if(r==REG_INST_PTR)return 26;if(r==REG_GFLAGS)return 25;
 auto it=regmap.find(r);if(it!=regmap.end())return it->second;if(nextreg>255)die("register map exhausted");UINT8 v=nextreg++;regmap[r]=v;regfile<<unsigned(v)<<"\t"<<REG_StringShort(r)<<"\n";return v;}
void addreg(UINT8 *a,unsigned n,UINT8 r){if(!r)return;for(unsigned i=0;i<n;i++){if(a[i]==r)return;if(!a[i]){a[i]=r;return;}}}
Code* getcode(INS ins){ADDRINT pc=INS_Address(ins);UINT32 size=INS_Size(ins);UINT8 bytes[16]={};if(PIN_SafeCopy(bytes,reinterpret_cast<void*>(pc),size)!=size)die("instruction bytes unavailable");
 ostringstream hexbytes;hexbytes<<hex<<setfill('0');for(unsigned i=0;i<size;i++)hexbytes<<setw(2)<<unsigned(bytes[i]);
 auto it=code.find(pc);if(it!=code.end()){if(it->second->bytes!=hexbytes.str())die("code changed at same PC; needs versioned trace");return it->second;}
 Code* c=new Code();memset(&c->rec,0,sizeof(c->rec));c->rec.ip=pc;c->size=size;c->bytes=hexbytes.str();c->dis=INS_Disassemble(ins);
 for(UINT32 i=0;i<INS_MaxNumRRegs(ins);i++)addreg(c->rec.src,4,regnum(INS_RegR(ins,i)));
 for(UINT32 i=0;i<INS_MaxNumWRegs(ins);i++)addreg(c->rec.dst,2,regnum(INS_RegW(ins,i)));
 bool control=(INS_IsBranch(ins)||INS_IsCall(ins))||INS_IsRet(ins);c->rec.branch=control;
 // Encode control-flow classes explicitly for Thermometer's legacy register classifier.
 if(control){UINT8 original[4];memcpy(original,c->rec.src,4);UINT8 target=0;for(unsigned q=0;q<4;q++)if(original[q] && original[q]!=6 && original[q]!=25 && original[q]!=26){target=original[q];break;}memset(c->rec.src,0,4);memset(c->rec.dst,0,2);c->rec.dst[0]=26;
  if(INS_IsRet(ins)){c->rec.src[0]=6;c->rec.dst[1]=6;}
  else if(INS_IsCall(ins)){c->rec.src[0]=6;c->rec.src[1]=26;c->rec.dst[1]=6;if(!INS_IsDirectControlFlow(ins))c->rec.src[2]=target;}
  else if(INS_HasFallThrough(ins)){c->rec.src[0]=26;c->rec.src[1]=25;}
  else if(!INS_IsDirectControlFlow(ins))c->rec.src[0]=target;
 }
 IMG img=IMG_FindByAddress(pc);string name=IMG_Valid(img)?IMG_Name(img):"[anonymous]";ADDRINT offset=IMG_Valid(img)?pc-IMG_LoadOffset(img):pc;
 dis<<hex<<pc<<"\t"<<size<<"\t"<<c->bytes<<"\t"<<c->dis<<"\t"<<name<<"\t"<<offset<<"\n";
 code[pc]=c;return c;
}
VOID instrument(TRACE tr,VOID*){
 for(BBL b=TRACE_BblHead(tr);BBL_Valid(b);b=BBL_Next(b)){
  auto key=make_pair(BBL_Address(b),BBL_NumIns(b));auto it=blocks.find(key);UINT32 id;
  if(it==blocks.end()){id=blocks.size()+1;blocks[key]=id;bl<<id<<"\t"<<hex<<key.first<<dec<<"\t"<<key.second<<"\n";}else id=it->second;
  BBL_InsertCall(b,IPOINT_BEFORE,AFUNPTR(block),IARG_UINT32,id,IARG_UINT32,BBL_NumIns(b),IARG_ADDRINT,BBL_Address(b),IARG_THREAD_ID,IARG_END);
  if(!trace)continue;
  UINT32 pos=0;
  for(INS ins=BBL_InsHead(b);INS_Valid(ins);ins=INS_Next(ins),pos++){
   Code*c=getcode(ins);
   INS_InsertIfCall(ins,IPOINT_BEFORE,AFUNPTR(enabled),IARG_UINT32,pos,IARG_END);
   INS_InsertThenCall(ins,IPOINT_BEFORE,AFUNPTR(beginInstruction),IARG_PTR,c,IARG_END);
   if(c->rec.branch){INS_InsertIfCall(ins,IPOINT_BEFORE,AFUNPTR(enabled),IARG_UINT32,pos,IARG_END);INS_InsertThenCall(ins,IPOINT_BEFORE,AFUNPTR(branch),IARG_BRANCH_TAKEN,IARG_END);}
   UINT32 load=0,store=0;
   for(UINT32 m=0;m<INS_MemoryOperandCount(ins);m++){
    if(INS_MemoryOperandIsRead(ins,m)){INS_InsertIfPredicatedCall(ins,IPOINT_BEFORE,AFUNPTR(enabled),IARG_UINT32,pos,IARG_END);INS_InsertThenPredicatedCall(ins,IPOINT_BEFORE,AFUNPTR(mem),IARG_UINT32,load++,IARG_BOOL,FALSE,IARG_MEMORYOP_EA,m,IARG_END);}
    if(INS_MemoryOperandIsWritten(ins,m)){INS_InsertIfPredicatedCall(ins,IPOINT_BEFORE,AFUNPTR(enabled),IARG_UINT32,pos,IARG_END);INS_InsertThenPredicatedCall(ins,IPOINT_BEFORE,AFUNPTR(mem),IARG_UINT32,store++,IARG_BOOL,TRUE,IARG_MEMORYOP_EA,m,IARG_END);}
   }
   INS_InsertIfCall(ins,IPOINT_BEFORE,AFUNPTR(enabled),IARG_UINT32,pos,IARG_END);INS_InsertThenCall(ins,IPOINT_BEFORE,AFUNPTR(emit),IARG_END);
  }
 }
}
VOID imageLoad(IMG img,VOID*){
 images<<"load\t"<<dec<<total<<"\t"<<IMG_Id(img)<<"\t"<<hex<<IMG_LowAddress(img)<<"\t"<<IMG_HighAddress(img)<<"\t"<<IMG_LoadOffset(img)<<"\t"<<IMG_Name(img)<<"\n";images.flush();
 if(IMG_IsMainExecutable(img)){RTN r=RTN_FindByName(img,"main");if(RTN_Valid(r))mainPC=RTN_Address(r);}
 else {ifstream in(IMG_Name(img).c_str(),ios::binary);if(in){ofstream out((Out.Value()+"/image-"+decstr(IMG_Id(img))+".elf").c_str(),ios::binary);out<<in.rdbuf();}}
}
VOID imageUnload(IMG img,VOID*){images<<"unload\t"<<dec<<total<<"\t"<<IMG_Id(img)<<"\n";images.flush();}
int main(int argc,char**argv){PIN_InitSymbols();if(PIN_Init(argc,argv))return 1;trace=Mode.Value()=="trace";
 if(trace){cerr<<"spec26_bbv is profile-only; use a per-thread tracer for instruction capture"<<endl;return 4;}
 PIN_InitLock(&profile_lock);
 bb.open(Out.Value()+"/bbv.txt");bl.open(Out.Value()+"/blocks.tsv");images.open(Out.Value()+"/images.tsv");dis.open(Out.Value()+"/code.tsv");meta.open(Out.Value()+"/counts.tsv");regfile.open(Out.Value()+"/registers.tsv");
 if(!bb||!bl||!images||!dis||!meta)return 2;
 if(trace){ifstream f(Regions.Value());Region r;while(f>>r.id>>r.start>>r.end){r.file=0;r.written=0;regions.push_back(r);}if(regions.empty())return 3;sort(regions.begin(),regions.end(),[](const Region&a,const Region&b){return a.end<b.end;});}
 IMG_AddInstrumentFunction(imageLoad,0);IMG_AddUnloadFunction(imageUnload,0);TRACE_AddInstrumentFunction(instrument,0);PIN_AddThreadStartFunction(threadStart,0);PIN_AddFiniFunction(finish,0);PIN_StartProgram();return 0;
}
