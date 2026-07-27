#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "defs.h"
#include "fcntl.h"
#include "proc.h"
#include "sleeplock.h"
#include "fs.h"
#include "file.h"


struct{
  struct spinlock lock;
  struct shared_page pages[MAX_SHARED_PAGES];
}shared_registry;

struct spinlock tickslock;
uint ticks;

extern char trampoline[], uservec[];

// in kernelvec.S, calls kerneltrap().
void kernelvec();

extern int devintr();

void
trapinit(void)
{
  initlock(&tickslock, "time");
  initlock(&shared_registry.lock, "shared_pages");
  memset(shared_registry.pages, 0, sizeof(shared_registry.pages));
}

// set up to take exceptions and traps while in the kernel.
void
trapinithart(void)
{
  w_stvec((uint64)kernelvec);
}

//
// handle an interrupt, exception, or system call from user space.
// called from, and returns to, trampoline.S
// return value is user satp for trampoline.S to switch to.
//
uint64
usertrap(void)
{
  int which_dev = 0;

  if((r_sstatus() & SSTATUS_SPP) != 0)
    panic("usertrap: not from user mode");

  // send interrupts and exceptions to kerneltrap(),
  // since we're now in the kernel.
  w_stvec((uint64)kernelvec);  //DOC: kernelvec

  struct proc *p = myproc();
  
  // save user program counter.
  p->trapframe->epc = r_sepc();
  
  if(r_scause() == 8){
    // system call

    if(killed(p))
      kexit(-1);

    // sepc points to the ecall instruction,
    // but we want to return to the next instruction.
    p->trapframe->epc += 4;

    // an interrupt will change sepc, scause, and sstatus,
    // so enable only now that we're done with those registers.
    intr_on();

    syscall();
  } else if((which_dev = devintr()) != 0){
    // ok
  }
  else if(r_scause() == 15 || r_scause() == 13 || r_scause() == 12){
    uint64 va = PGROUNDDOWN(r_stval());

    if(va >= MAXVA)
      goto err1;

    if(killed(p))
      kexit(-1);

    pte_t *pte = walk(p->pagetable, va, 0);
    if(pte != 0 && (*pte & PTE_V) && (*pte & PTE_U) && (*pte & PTE_COW)){
      uint64 pa = PTE2PA(*pte);
      uint64 flags = PTE_FLAGS(*pte);
      char *mem;

      flags = (flags & ~PTE_COW) | PTE_W;
      if((mem = kalloc()) == 0)
        goto err1;

      memmove(mem, (char *)pa, PGSIZE);
      uvmunmap(p->pagetable, PGROUNDDOWN(va), 1, 0);
      if(mappages(p->pagetable, PGROUNDDOWN(va), PGSIZE, (uint64)mem, flags) != 0){
        kfree(mem);
        goto err1;
      }
      kfree((void *)pa);
    } else {
      int i;
      struct vma *vmas = p->vmas;
      for(i = 0; i < MAX_VMA; i++){
        if(vmas[i].used && (uint64)vmas[i].startva <= va &&
           va < (uint64)(vmas[i].startva) + vmas[i].len)
          break;
      }
      if(i == MAX_VMA)
        goto err1;

      struct vma curr_vma = vmas[i];

      if(r_scause() == 15 && !(curr_vma.prot & PROT_WRITE))
        goto err1;

      uint64 perm = PTE_U;
      if(curr_vma.prot & PROT_READ)
        perm |= PTE_R;
      if(curr_vma.prot & PROT_WRITE)
        perm |= PTE_W;

      void *pa;

      if(curr_vma.flags & MAP_PRIVATE){
        if((pa = kalloc()) == 0)
          goto err1;
        memset(pa, 0, PGSIZE);
        struct file *f = curr_vma.f;
        int n = 0;
        if(curr_vma.f){
          int curr_offset = vmas[i].offset + (va - (uint64)curr_vma.startva_initial);
          n = PGSIZE;
          if(n > vmas[i].len - curr_offset)
            n = vmas[i].len - curr_offset;
          readi(f->ip, 0, (uint64)pa, curr_offset, n);
        }
      } else {
        struct shared_page *page = 0;
        int curr_offset = vmas[i].offset + (va - (uint64)curr_vma.startva_initial);
        acquire(&shared_registry.lock);
        for(int j = 0; j < MAX_SHARED_PAGES; j++){
          if(shared_registry.pages[j].ref_count > 0 &&
             shared_registry.pages[j].ip == curr_vma.f->ip &&
             shared_registry.pages[j].offset == curr_offset){
            page = &shared_registry.pages[j];
            page->ref_count++;
            break;
          }
        }
        release(&shared_registry.lock);
        if(page){
          pa = (void *)page->pa;
        } else {
          if((pa = kalloc()) == 0)
            goto err1;
          memset(pa, 0, PGSIZE);
          struct file *f = curr_vma.f;
          int n = 0;
          if(curr_vma.f){
            int curr_offset = vmas[i].offset + (va - (uint64)curr_vma.startva_initial);
            n = PGSIZE;
            if(n > vmas[i].len - curr_offset)
              n = vmas[i].len - curr_offset;
            ilock(f->ip);
            readi(f->ip, 0, (uint64)pa, curr_offset, n);
            iunlock(f->ip);
          }
          acquire(&shared_registry.lock);
          for(int j = 0; j < MAX_SHARED_PAGES; j++){
            if(shared_registry.pages[j].ref_count == 0){
              shared_registry.pages[j].ip = curr_vma.f->ip;
              shared_registry.pages[j].offset = curr_offset;
              shared_registry.pages[j].pa = (uint64)pa;
              shared_registry.pages[j].ref_count = 1;
              break;
            }
          }
          release(&shared_registry.lock);
        }
      }

      if(mappages(p->pagetable, va, PGSIZE, (uint64)pa, perm) < 0){
        kfree(pa);
        goto err1;
      }
    }
  } else {
    err1:
    printf("usertrap(): unexpected scause 0x%lx pid=%d\n", r_scause(), p->pid);
    printf("            sepc=0x%lx stval=0x%lx\n", r_sepc(), r_stval());
    setkilled(p);
  }
  // ret:
  if(killed(p))
    kexit(-1);

  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2)
    yield();

  prepare_return();

  // the user page table to switch to, for trampoline.S
  uint64 satp = MAKE_SATP(p->pagetable);

  // return to trampoline.S; satp value in a0.
  return satp;
}

//
// set up trapframe and control registers for a return to user space
//
void
prepare_return(void)
{
  struct proc *p = myproc();

  // we're about to switch the destination of traps from
  // kerneltrap() to usertrap(). because a trap from kernel
  // code to usertrap would be a disaster, turn off interrupts.
  intr_off();

  // send syscalls, interrupts, and exceptions to uservec in trampoline.S
  uint64 trampoline_uservec = TRAMPOLINE + (uservec - trampoline);
  w_stvec(trampoline_uservec);

  // set up trapframe values that uservec will need when
  // the process next traps into the kernel.
  p->trapframe->kernel_satp = r_satp();         // kernel page table
  p->trapframe->kernel_sp = p->kstack + PGSIZE; // process's kernel stack
  p->trapframe->kernel_trap = (uint64)usertrap;
  p->trapframe->kernel_hartid = r_tp();         // hartid for cpuid()

  // set up the registers that trampoline.S's sret will use
  // to get to user space.
  
  // set S Previous Privilege mode to User.
  unsigned long x = r_sstatus();
  x &= ~SSTATUS_SPP; // clear SPP to 0 for user mode
  x |= SSTATUS_SPIE; // enable interrupts in user mode
  w_sstatus(x);

  // set S Exception Program Counter to the saved user pc.
  w_sepc(p->trapframe->epc);
}

// interrupts and exceptions from kernel code go here via kernelvec,
// on whatever the current kernel stack is.
void 
kerneltrap()
{
  int which_dev = 0;
  uint64 sepc = r_sepc();
  uint64 sstatus = r_sstatus();
  uint64 scause = r_scause();
  
  if((sstatus & SSTATUS_SPP) == 0)
    panic("kerneltrap: not from supervisor mode");
  if(intr_get() != 0)
    panic("kerneltrap: interrupts enabled");

  if((which_dev = devintr()) == 0){
    // interrupt or trap from an unknown source
    printf("scause=0x%lx sepc=0x%lx stval=0x%lx\n", scause, r_sepc(), r_stval());
    backtrace();
    panic("kerneltrap");
  }

  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2 && myproc() != 0)
    yield();

  // the yield() may have caused some traps to occur,
  // so restore trap registers for use by kernelvec.S's sepc instruction.
  w_sepc(sepc);
  w_sstatus(sstatus);
}

void
clockintr()
{
  if(cpuid() == 0){
    acquire(&tickslock);
    ticks++;
    wakeup(&ticks);
    release(&tickslock);
  }

  // ask for the next timer interrupt. this also clears
  // the interrupt request. 1000000 is about a tenth
  // of a second.
  w_stimecmp(r_time() + 1000000);
}

// check if it's an external interrupt or software interrupt,
// and handle it.
// returns 2 if timer interrupt,
// 1 if other device,
// 0 if not recognized.
int
devintr()
{
  uint64 scause = r_scause();

  if(scause == 0x8000000000000009L){
    // this is a supervisor external interrupt, via PLIC.

    // irq indicates which device interrupted.
    int irq = plic_claim();

    if(irq == UART0_IRQ){
      uartintr();
    } else if(irq == VIRTIO0_IRQ){
      virtio_disk_intr();
    } else if(irq){
      printf("unexpected interrupt irq=%d\n", irq);
    }

    // the PLIC allows each device to raise at most one
    // interrupt at a time; tell the PLIC the device is
    // now allowed to interrupt again.
    if(irq)
      plic_complete(irq);

    return 1;
  } else if(scause == 0x8000000000000005L){
    // timer interrupt.
    clockintr();
    return 2;
  } else {
    return 0;
  }
}

