#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "proc.h"
#include "vm.h"
#include "fcntl.h"
#include "sleeplock.h"
#include "fs.h"
#include "file.h"

extern struct{
  struct spinlock lock;
  struct shared_page pages[MAX_SHARED_PAGES];
}shared_registry;

uint64
sys_exit(void)
{
  int n;
  argint(0, &n);
  kexit(n);
  return 0;  // not reached
}

uint64
sys_getpid(void)
{
  return myproc()->pid;
}

uint64
sys_fork(void)
{
  asm volatile("fence iorw, iorw");
  return kfork();
}

uint64
sys_wait(void)
{
  uint64 p;
  argaddr(0, &p);
  return kwait(p);
}

uint64
sys_sbrk(void)
{
  uint64 addr;
  int t;
  int n;

  argint(0, &n);
  argint(1, &t);
  addr = myproc()->sz;

  if(t == SBRK_EAGER || n < 0) {
    if(growproc(n) < 0) {
      return -1;
    }
  } else {
    // Lazily allocate memory for this process: increase its memory
    // size but don't allocate memory. If the processes uses the
    // memory, vmfault() will allocate it.
    if(addr + n < addr)
      return -1;
    myproc()->sz += n;
  }
  return addr;
}

uint64
sys_pause(void)
{
  int n;
  uint ticks0;

  argint(0, &n);
  if(n < 0)
    n = 0;
  acquire(&tickslock);
  ticks0 = ticks;
  while(ticks - ticks0 < n){
    if(killed(myproc())){
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}

uint64
sys_kill(void)
{
  int pid;

  argint(0, &pid);
  return kkill(pid);
}

// return how many clock tick interrupts have occurred
// since start.
uint64
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}

uint64
sys_mmap(void){
  
  uint64 len;
  int prot;
  int flags;
  int fd;
  uint64 offset;
  
  argaddr(1,&len);
  argint(2,&prot);
  argint(3,&flags);
  argint(4,&fd);
  argaddr(5,&offset);

  struct proc * p = myproc();
  struct file * f;
  if(fd < 0 || fd >= NOFILE || (f=p->ofile[fd]) == 0)
    return -1;

  // printf("fwritable %d\n",f->writable);
  
  if(!(f->writable) && (prot & PROT_WRITE)){
    if(!(flags & MAP_PRIVATE)) return -1;
  }

  int i = 0;
  uint64 startva = PGROUNDUP(p->sz);
  p->sz += len;

  for(i = 0;i<16;i++){
    if(p->vmas[i].used == 0)
      break;
  }

  p->vmas[i].startva = (void *)startva;
  p->vmas[i].len = len;
  p->vmas[i].prot = prot;
  p->vmas[i].flags = flags;
  p->vmas[i].f = f;
  p->vmas[i].offset = offset;
  p->vmas[i].used = 1;
  p->vmas[i].startva_initial = startva;

  // printf("file len %ld",len);
  
  filedup(f);
  // printf("returning mmap\n");
  return startva;
}

uint64
sys_munmap(void){
  
  uint64 va,len;

  argaddr(0,&va);
  argaddr(1,&len);

  struct proc * p = myproc();
  struct vma *vmas = p->vmas;
  // printf("in unmap %d\n",p->pid);
  int i;
  for(i = 0;i<MAX_VMA;i++){
    if(vmas[i].used && (uint64)vmas[i].startva <= va && va < (uint64)(vmas[i].startva)+vmas[i].len)
        break;
  }

  // printf("i == %d\n",i);
  if(i==MAX_VMA) {
    return 0;
  }

  if((vmas[i].flags & MAP_SHARED)){

    uint64 va1 = va;
    
    int ll = len;
    int ip_size = vmas[i].f->ip->size;
    int max_file_va = vmas[i].startva_initial + ip_size;

    if(max_file_va - va < ll) ll = max_file_va - va;
    // printf("ll : %d,max_file_va: %d,ip_size: %d\n",ll,max_file_va,ip_size);

    for(int j = 0;j<ll;j+=PGSIZE){
    
      pte_t * pte = walk(p->pagetable,va1,0);
      if(pte == 0 || !(*pte & PTE_V))
        continue;
      uint64 pa = PTE2PA(*pte);

      int to_write = PGSIZE;
      
      if(ll - j < PGSIZE) to_write = ll - j; 
      
      vmas[i].f->off = vmas[i].offset + (va1 - (uint64)vmas[i].startva_initial);

      // printf("to_write %d , va1 %ld , offset %d",to_write,va1,vmas[i].f->off);
      
      filewrite(vmas[i].f,va1,to_write);

      vmas[i].f->off = vmas[i].offset;
      // int ret = writei(vmas[i].f->ip, 1, va1, file_offset, to_write);
      // printf("ret %d\n",ret);
      va1 += to_write;
      // printf("munmap: pa : %ld\n",pa);
      acquire(&shared_registry.lock);
      for(int k = 0;k<MAX_SHARED_PAGES;k++){
        if(shared_registry.pages[k].ref_count > 0 &&
          shared_registry.pages[k].pa == pa){
          // printf("munmap: decr ref_count for shared page pa : %ld, old ref count: %d\n",shared_registry.pages[k].pa,shared_registry.pages[k].ref_count);
          shared_registry.pages[k].ref_count--;
          
          if(shared_registry.pages[k].ref_count == 0){
              kfree((void*)shared_registry.pages[k].pa);
              // printf("munmap: freed shared page pa : %ld\n",shared_registry.pages[k].pa);
              shared_registry.pages[k].pa = 0;
          }

          break;
        }
      }
      release(&shared_registry.lock);
    }
  }
  
  if (vmas[i].flags & MAP_PRIVATE ){
    // pte_t * pte = walk(p->pagetable,va,0);
    // uint64 pa = PTE2PA(*pte);
    // printf("munmap: freed private page pa : %ld\n",pa);
    uvmunmap(p->pagetable,va,PGROUNDUP(len)/PGSIZE,1);
  }
  else{
    uvmunmap(p->pagetable,va,PGROUNDUP(len)/PGSIZE,0);
    
  }

  vmas[i].len -= len;
  if((uint64)vmas[i].startva == va) {
    vmas[i].startva = (void *)va + len;
  }
  if(vmas[i].len <= 0){
    // printf("closing\n");
    fileclose(vmas[i].f);
    vmas[i].used = 0;
  }
  
  return 1;
}
