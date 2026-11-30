"""Low-volume W303 trace for the previously observed set_irp_result stall.

The watchdog stage values map as follows: 1-4 request handler/handle lifetime,
10-19 IRP queue and references, 20-23 completion payload allocation,
30-37 IOSB completion, 40-48 APC, async-fd reselection, and async release,
and 50-64 APC creation, signal, queue insertion, and wakeup. Values 65-76
split OrbisDesk's pthread registry lock, pthread_kill, and unlock/restore
path; 80-89 split the final IRP destructor; 90-101 split its final object
release; 110-135 split free_object and the wrapped allocator lock/free path:
110-111 enter the IRP free path; 112/113 distinguish waiting for OrbisDesk's
native heap lock from being inside musl free; 114-115 mark return from free
and lock release; 120-122 bracket security-descriptor/object-count cleanup;
130-135 distinguish the final object free and its allocator-lock/free stages.
The trace writes no per-request records; fd.c samples this value only when
its existing server-step watchdog reports a stuck step.
"""


def replace_once(text, old, new, label):
    count = text.count(old)
    if count != 1:
        raise SystemExit(f"Unexpected pinned Wine context in {label}: expected once, found {count}")
    return text.replace(old, new)


def instrument_device_source(text):
    start = text.index("static void irp_call_destroy( struct object *obj )\n{")
    end = text.index("\nstatic struct irp_call *create_irp", start)
    old = text[start:end].rstrip()
    if old.count("release_object( irp->iosb )") != 1 or old.count("release_object( irp->thread )") != 1:
        raise SystemExit("Unexpected pinned Wine context in server/device.c IRP destructor")
    text = text[:start] + """static void irp_call_destroy( struct object *obj )
{
    struct irp_call *irp = (struct irp_call *)obj;
#ifdef __ORBIS__
    extern volatile int pw_irp_stage;
    pw_irp_stage = 80;
#endif
    if (irp->async)
    {
#ifdef __ORBIS__
        pw_irp_stage = 81;
#endif
        async_terminate( irp->async, STATUS_CANCELLED );
#ifdef __ORBIS__
        pw_irp_stage = 82;
#endif
        release_object( irp->async );
    }
#ifdef __ORBIS__
    pw_irp_stage = 83;
#endif
    if (irp->iosb)
    {
#ifdef __ORBIS__
        pw_irp_stage = 84;
#endif
        release_object( irp->iosb );
#ifdef __ORBIS__
        pw_irp_stage = 85;
#endif
    }
    if (irp->file)
    {
#ifdef __ORBIS__
        pw_irp_stage = 86;
#endif
        release_object( irp->file );
#ifdef __ORBIS__
        pw_irp_stage = 87;
#endif
    }
    if (irp->thread)
    {
#ifdef __ORBIS__
        pw_irp_stage = 88;
#endif
        release_object( irp->thread );
#ifdef __ORBIS__
        pw_irp_stage = 89;
#endif
    }
}
""" + text[end+1:]
    text = replace_once(
        text,
        """static void set_irp_result( struct irp_call *irp, unsigned int status,
                            const void *out_data, data_size_t out_size, data_size_t result )
{""",
        """#ifdef __ORBIS__
/* W303 Hollow Knight: fd.c's stuck watchdog reads this only after five seconds. */
volatile int pw_irp_stage, pw_irp_apc_target;
void *volatile pw_irp_release_obj;
#define PW_IRP_STAGE(n) do { if (pw_irp_stage) pw_irp_stage = (n); } while (0)
#else
#define PW_IRP_STAGE(n) do { } while (0)
#endif

static void set_irp_result( struct irp_call *irp, unsigned int status,
                            const void *out_data, data_size_t out_size, data_size_t result )
{""",
        "server/device.c declaration",
    )
    text = replace_once(
        text,
        """    struct device_file *file = irp->file;

    if (!file) return;  /* already finished */

    /* remove it from the device queue */
    list_remove( &irp->dev_entry );
    irp->file = NULL;
    if (irp->async)
    {
        out_size = min( irp->iosb->out_size, out_size );
        async_request_complete_alloc( irp->async, status, result, out_size, out_data );
        release_object( irp->async );
        irp->async = NULL;
    }

    release_object( irp );  /* no longer on the device queue */
    release_object( file );
}""",
        """    struct device_file *file = irp->file;

    PW_IRP_STAGE( 10 );  /* set_irp_result entered */
    if (!file) { PW_IRP_STAGE( 11 ); return; }  /* already finished */

    PW_IRP_STAGE( 12 );  /* unlink IRP from device queue */
    list_remove( &irp->dev_entry );
    irp->file = NULL;
    PW_IRP_STAGE( 13 );
    if (irp->async)
    {
        out_size = min( irp->iosb->out_size, out_size );
        PW_IRP_STAGE( 14 );  /* async_request_complete_alloc */
        async_request_complete_alloc( irp->async, status, result, out_size, out_data );
        PW_IRP_STAGE( 15 );
        release_object( irp->async );
        PW_IRP_STAGE( 16 );
        irp->async = NULL;
    }

    PW_IRP_STAGE( 17 );  /* release IRP */
    release_object( irp );
    PW_IRP_STAGE( 18 );  /* release device file */
    release_object( file );
    PW_IRP_STAGE( 19 );
}""",
        "server/device.c completion",
    )
    text = replace_once(
        text,
        """DECL_HANDLER(set_irp_result)
{
    struct irp_call *irp;

    if ((irp = (struct irp_call *)get_handle_obj( current->process, req->handle, 0, &irp_call_ops )))
    {
        set_irp_result( irp, req->status, get_req_data(), get_req_data_size(), req->size );
        close_handle( current->process, req->handle );  /* avoid an extra round-trip for close */
        release_object( irp );
    }
}""",
        """DECL_HANDLER(set_irp_result)
{
    struct irp_call *irp;

#ifdef __ORBIS__
    pw_irp_stage = 1;  /* request 139: handle lookup */
    pw_irp_apc_target = 0;
#endif
    if ((irp = (struct irp_call *)get_handle_obj( current->process, req->handle, 0, &irp_call_ops )))
    {
#ifdef __ORBIS__
        pw_irp_stage = 2;
#endif
        set_irp_result( irp, req->status, get_req_data(), get_req_data_size(), req->size );
#ifdef __ORBIS__
        pw_irp_stage = 3;  /* close request handle */
#endif
        close_handle( current->process, req->handle );
#ifdef __ORBIS__
        pw_irp_stage = 4;  /* release lookup reference */
        pw_irp_release_obj = irp;
#endif
        release_object( irp );
#ifdef __ORBIS__
        pw_irp_stage = 5;
        pw_irp_release_obj = NULL;
#endif
    }
#ifdef __ORBIS__
    pw_irp_stage = 0;
#endif
}""",
        "server/device.c request handler",
    )
    return text


def instrument_object_source(text):
    text = replace_once(text, "#include <stdlib.h>", "#include <stdlib.h>\n#include <stdint.h>",
                        "server/object.c uintptr_t include")
    text = replace_once(
        text,
        """void release_object( void *ptr )
{
    struct object *obj = (struct object *)ptr;
    assert( obj->refcount );
    if (!--obj->refcount)
    {
        assert( !obj->handle_count );
        /* if the refcount is 0, nobody can be in the wait queue */
        assert( list_empty( &obj->wait_queue ));
        free_kernel_objects( obj );
        unlink_named_object( obj );
        if (obj->ops->destroy) obj->ops->destroy( obj );
        free_object( obj );
    }
}""",
        """void release_object( void *ptr )
{
    struct object *obj = (struct object *)ptr;
#ifdef __ORBIS__
    extern volatile int pw_irp_stage;
    extern void *volatile pw_irp_release_obj;
    int trace_irp = ptr == pw_irp_release_obj;
    if (trace_irp) pw_irp_stage = 90;
#endif
    assert( obj->refcount );
#ifdef __ORBIS__
    if (trace_irp) pw_irp_stage = 91;
#endif
    if (!--obj->refcount)
    {
#ifdef __ORBIS__
        if (trace_irp) pw_irp_stage = 92;
#endif
        assert( !obj->handle_count );
        /* if the refcount is 0, nobody can be in the wait queue */
        assert( list_empty( &obj->wait_queue ));
#ifdef __ORBIS__
        if (trace_irp) pw_irp_stage = 93;
#endif
        free_kernel_objects( obj );
#ifdef __ORBIS__
        if (trace_irp) pw_irp_stage = 94;
#endif
        unlink_named_object( obj );
#ifdef __ORBIS__
        if (trace_irp) pw_irp_stage = 95;
#endif
        if (obj->ops->destroy)
        {
#ifdef __ORBIS__
            if (trace_irp) pw_irp_stage = 96;
#endif
            obj->ops->destroy( obj );
#ifdef __ORBIS__
            if (trace_irp) pw_irp_stage = 97;
#endif
        }
        free_object( obj );
#ifdef __ORBIS__
        if (trace_irp) pw_irp_stage = 98;
#endif
    }
#ifdef __ORBIS__
    else if (trace_irp) pw_irp_stage = 101;
#endif
}""",
        "server/object.c final IRP release",
    )
    return replace_once(
        text,
        """static void free_object( struct object *obj )
{
    free( obj->sd );
    obj->ops->type->obj_count--;
#ifdef DEBUG_OBJECTS
    list_remove( &obj->obj_list );
    memset( obj, 0xaa, obj->ops->size );
#endif
    free( obj );
}""",
        """static void free_object( struct object *obj )
{
#ifdef __ORBIS__
    extern volatile int pw_irp_stage;
    extern void *volatile pw_irp_release_obj;
    extern volatile uintptr_t pw_irp_heap_target_thread;
    extern uintptr_t pw_irp_heap_current_thread(void);
    int trace_irp = (void *)obj == pw_irp_release_obj;
    if (trace_irp)
    {
        __atomic_store_n(&pw_irp_heap_target_thread, pw_irp_heap_current_thread(), __ATOMIC_RELAXED);
        __atomic_store_n(&pw_irp_stage, 110, __ATOMIC_RELAXED);  /* enter free_object */
    }
#endif
#ifdef __ORBIS__
    if (trace_irp) __atomic_store_n(&pw_irp_stage, 111, __ATOMIC_RELAXED);
#endif
    /* 112 waits for the native heap lock, 113 is inside musl free, 114 is
     * after musl free, and 115 is after the lock is released. */
    free( obj->sd );
#ifdef __ORBIS__
    if (trace_irp) __atomic_store_n(&pw_irp_stage, 120, __ATOMIC_RELAXED);
#endif
#ifdef __ORBIS__
    if (trace_irp) __atomic_store_n(&pw_irp_stage, 121, __ATOMIC_RELAXED);  /* update object-type count */
#endif
    obj->ops->type->obj_count--;
#ifdef __ORBIS__
    if (trace_irp) __atomic_store_n(&pw_irp_stage, 122, __ATOMIC_RELAXED);
#endif
#ifdef DEBUG_OBJECTS
    list_remove( &obj->obj_list );
    memset( obj, 0xaa, obj->ops->size );
#endif
#ifdef __ORBIS__
    if (trace_irp) __atomic_store_n(&pw_irp_stage, 130, __ATOMIC_RELAXED);
#endif
    free( obj );
#ifdef __ORBIS__
    if (trace_irp) __atomic_store_n(&pw_irp_stage, 135, __ATOMIC_RELAXED);
#endif
}""",
        "server/object.c final IRP object storage release",
    )


def instrument_async_source(text):
    text = replace_once(
        text,
        "void async_terminate( struct async *async, unsigned int status )\n{",
        """#ifdef __ORBIS__
extern volatile int pw_irp_stage;
#define PW_IRP_STAGE(n) do { if (pw_irp_stage) pw_irp_stage = (n); } while (0)
#else
#define PW_IRP_STAGE(n) do { } while (0)
#endif

void async_terminate( struct async *async, unsigned int status )
{""",
        "server/async.c declaration",
    )
    text = replace_once(text,
        """    struct iosb *iosb = async->iosb;

    if (async->terminated) return;

    async->terminated = 1;""",
        """    struct iosb *iosb = async->iosb;

    PW_IRP_STAGE( 40 );
    if (async->terminated) { PW_IRP_STAGE( 41 ); return; }

    async->terminated = 1;""",
        "server/async.c terminate entry")
    text = replace_once(text, "    grab_object( async );\n\n    if (!async->direct_result)",
        "    PW_IRP_STAGE( 42 );  /* temporary async reference */\n    grab_object( async );\n\n    if (!async->direct_result)",
        "server/async.c temporary reference")
    text = replace_once(text,
        """        thread_queue_apc( async->thread->process, async->thread, &async->obj, &data );
    }

    async_reselect( async );

    release_object( async );""",
        """        PW_IRP_STAGE( 43 );  /* queue completion APC */
        thread_queue_apc( async->thread->process, async->thread, &async->obj, &data );
        PW_IRP_STAGE( 44 );
    }

    PW_IRP_STAGE( 45 );  /* reselect async fd */
    async_reselect( async );
    PW_IRP_STAGE( 46 );

    PW_IRP_STAGE( 47 );  /* release temporary reference */
    release_object( async );
    PW_IRP_STAGE( 48 );""",
        "server/async.c terminate tail")
    text = replace_once(text,
        """void async_request_complete( struct async *async, unsigned int status, data_size_t result,
                             data_size_t out_size, void *out_data )
{
    struct iosb *iosb = async_get_iosb( async );""",
        """void async_request_complete( struct async *async, unsigned int status, data_size_t result,
                             data_size_t out_size, void *out_data )
{
    struct iosb *iosb;

    PW_IRP_STAGE( 30 );  /* resolve IOSB */
    iosb = async_get_iosb( async );
    PW_IRP_STAGE( 31 );""",
        "server/async.c request completion entry")
    text = replace_once(text,
        """    if (iosb->status != STATUS_PENDING)
    {
        release_object( iosb );
        free( out_data );
        return;
    }

    iosb->status = status;""",
        """    if (iosb->status != STATUS_PENDING)
    {
        PW_IRP_STAGE( 32 );
        release_object( iosb );
        PW_IRP_STAGE( 33 );
        free( out_data );
        return;
    }

    PW_IRP_STAGE( 34 );  /* update IOSB */
    iosb->status = status;""",
        "server/async.c IOSB update")
    text = replace_once(text,
        """    release_object( iosb );

    async_terminate( async, status );
}""",
        """    PW_IRP_STAGE( 35 );  /* release IOSB */
    release_object( iosb );

    PW_IRP_STAGE( 36 );  /* enter async_terminate */
    async_terminate( async, status );
    PW_IRP_STAGE( 37 );
}""",
        "server/async.c IOSB release")
    text = replace_once(text,
        """    void *out_data_copy = NULL;

    if (out_size && !(out_data_copy = memdup( out_data, out_size )))""",
        """    void *out_data_copy = NULL;

    PW_IRP_STAGE( 20 );  /* copy completion payload */
    if (out_size && !(out_data_copy = memdup( out_data, out_size )))""",
        "server/async.c payload copy")
    text = replace_once(text,
        """        async_terminate( async, STATUS_NO_MEMORY );
        return;
    }

    async_request_complete( async, status, result, out_size, out_data_copy );""",
        """        PW_IRP_STAGE( 21 );
        async_terminate( async, STATUS_NO_MEMORY );
        return;
    }

    PW_IRP_STAGE( 22 );
    async_request_complete( async, status, result, out_size, out_data_copy );
    PW_IRP_STAGE( 23 );""",
        "server/async.c payload completion")
    return text


def instrument_thread_source(text):
    text = replace_once(
        text,
        "static int queue_apc( struct process *process, struct thread *thread, struct thread_apc *apc )\n{",
        """#ifdef __ORBIS__
extern volatile int pw_irp_stage;
extern volatile int pw_irp_apc_target;
#define PW_IRP_STAGE(n) do { if (pw_irp_stage) pw_irp_stage = (n); } while (0)
#else
#define PW_IRP_STAGE(n) do { } while (0)
#endif

static int queue_apc( struct process *process, struct thread *thread, struct thread_apc *apc )
{""",
        "server/thread.c APC queue declaration",
    )
    text = replace_once(
        text,
        """static int queue_apc( struct process *process, struct thread *thread, struct thread_apc *apc )
{
    struct list *queue;

    if (thread && thread->state == TERMINATED && process)""",
        """static int queue_apc( struct process *process, struct thread *thread, struct thread_apc *apc )
{
    struct list *queue;

    PW_IRP_STAGE( 50 );
    if (thread && thread->state == TERMINATED && process)""",
        "server/thread.c APC queue entry",
    )
    text = replace_once(
        text,
        """        if (queue == &thread->system_apc && list_empty( queue ) && !is_in_apc_wait( thread ))
        {
            if (!send_thread_signal( thread, SIGUSR1 )) return 0;
        }""",
        """        if (queue == &thread->system_apc && list_empty( queue ) && !is_in_apc_wait( thread ))
        {
            PW_IRP_STAGE( 51 );  /* wake target so it can check for a system APC */
            if (!send_thread_signal( thread, SIGUSR1 )) { PW_IRP_STAGE( 52 ); return 0; }
            PW_IRP_STAGE( 53 );
        }""",
        "server/thread.c APC signal",
    )
    text = replace_once(
        text,
        """        /* cancel a possible previous APC with the same owner */
        if (apc->owner) thread_cancel_apc( thread, apc->owner, apc->call.type );""",
        """        /* cancel a possible previous APC with the same owner */
        PW_IRP_STAGE( 54 );
        if (apc->owner) thread_cancel_apc( thread, apc->owner, apc->call.type );
        PW_IRP_STAGE( 55 );""",
        "server/thread.c APC cancellation",
    )
    text = replace_once(
        text,
        """    grab_object( apc );
    list_add_tail( queue, &apc->entry );
    if (!list_prev( queue, &apc->entry ))  /* first one */
    {
        if (apc->call.type == APC_USER && thread->alert_sync)
            signal_inproc_sync( thread->alert_sync );
        wake_thread( thread );
    }

    return 1;""",
        """    PW_IRP_STAGE( 56 );
    grab_object( apc );
    list_add_tail( queue, &apc->entry );
    PW_IRP_STAGE( 57 );
    if (!list_prev( queue, &apc->entry ))  /* first one */
    {
        if (apc->call.type == APC_USER && thread->alert_sync)
            signal_inproc_sync( thread->alert_sync );
        PW_IRP_STAGE( 58 );
        wake_thread( thread );
        PW_IRP_STAGE( 59 );
    }

    PW_IRP_STAGE( 60 );
    return 1;""",
        "server/thread.c APC insertion and wake",
    )
    text = replace_once(
        text,
        """int thread_queue_apc( struct process *process, struct thread *thread, struct object *owner, const union apc_call *call_data )
{
    struct thread_apc *apc;
    int ret = 0;

    if ((apc = create_apc( owner, call_data )))
    {
        ret = queue_apc( process, thread, apc );
        release_object( apc );
    }
    return ret;
}""",
        """int thread_queue_apc( struct process *process, struct thread *thread, struct object *owner, const union apc_call *call_data )
{
    struct thread_apc *apc;
    int ret = 0;

    PW_IRP_STAGE( 61 );
    if (pw_irp_stage) pw_irp_apc_target = thread ? thread->id : 0;
    if ((apc = create_apc( owner, call_data )))
    {
        PW_IRP_STAGE( 62 );
        ret = queue_apc( process, thread, apc );
        PW_IRP_STAGE( 63 );
        release_object( apc );
        PW_IRP_STAGE( 64 );
    }
    return ret;
}""",
        "server/thread.c APC create and release",
    )
    return text


def instrument_thread_registry_source(text):
    text = replace_once(
        text,
        '#include "pw_thread_quiesce.h"\n',
        '''#include "pw_thread_quiesce.h"
#ifdef __ORBIS__
extern volatile int pw_irp_stage;
static _Thread_local int pw_irp_trace_thread_kill;
#define PW_IRP_THREAD_STAGE(n) do { if (pw_irp_trace_thread_kill && pw_irp_stage) pw_irp_stage = (n); } while (0)
#else
#define PW_IRP_THREAD_STAGE(n) do { } while (0)
#endif
''',
        "platform/ps4/pw_wine_threads.c trace declaration",
    )
    text = replace_once(
        text,
        '''static int thread_lock(sigset_t *previous)
{
    sigset_t set;sigemptyset(&set);sigaddset(&set,SIGQUIT);
    if(pw_wine_pthread_sigmask(SIG_BLOCK,&set,previous)) {registry_reliable=0;return -1;}
    if(pthread_mutex_lock(&lock)) {
        registry_reliable=0;pw_wine_pthread_sigmask(SIG_SETMASK,previous,NULL);return -1;
    }
    return 0;
}''',
        '''static int thread_lock(sigset_t *previous)
{
    sigset_t set;sigemptyset(&set);sigaddset(&set,SIGQUIT);
    PW_IRP_THREAD_STAGE( 66 );  /* before signal-mask update */
    if(pw_wine_pthread_sigmask(SIG_BLOCK,&set,previous)) {registry_reliable=0;return -1;}
    PW_IRP_THREAD_STAGE( 67 );
    PW_IRP_THREAD_STAGE( 68 );  /* before registry mutex acquisition */
    if(pthread_mutex_lock(&lock)) {
        registry_reliable=0;pw_wine_pthread_sigmask(SIG_SETMASK,previous,NULL);return -1;
    }
    PW_IRP_THREAD_STAGE( 69 );
    return 0;
}''',
        "platform/ps4/pw_wine_threads.c registry lock",
    )
    text = replace_once(
        text,
        '''static void thread_unlock(const sigset_t *previous)
{
    pthread_mutex_unlock(&lock);
    if(pw_wine_pthread_sigmask(SIG_SETMASK,previous,NULL))registry_reliable=0;
}''',
        '''static void thread_unlock(const sigset_t *previous)
{
    PW_IRP_THREAD_STAGE( 73 );  /* before registry mutex release */
    pthread_mutex_unlock(&lock);
    PW_IRP_THREAD_STAGE( 74 );
    PW_IRP_THREAD_STAGE( 75 );  /* before restoring signal mask */
    if(pw_wine_pthread_sigmask(SIG_SETMASK,previous,NULL))registry_reliable=0;
    PW_IRP_THREAD_STAGE( 76 );
}''',
        "platform/ps4/pw_wine_threads.c registry unlock",
    )
    text = replace_once(
        text,
        '''    sigset_t previous;if(thread_lock(&previous)) {errno=ENOSYS;return -1;}
    Entry *entry=find_locked(tid);
    status=!registry_reliable?ENOSYS:entry?pthread_kill(entry->thread,orbis):ESRCH;
    thread_unlock(&previous);''',
        '''    sigset_t previous;
    pw_irp_trace_thread_kill = pw_irp_stage != 0;
    PW_IRP_THREAD_STAGE( 65 );  /* enter registry lookup/lock */
    if(thread_lock(&previous)) {pw_irp_trace_thread_kill=0;errno=ENOSYS;return -1;}
    PW_IRP_THREAD_STAGE( 70 );
    Entry *entry=find_locked(tid);
    PW_IRP_THREAD_STAGE( 71 );  /* before pthread_kill */
    status=!registry_reliable?ENOSYS:entry?pthread_kill(entry->thread,orbis):ESRCH;
    PW_IRP_THREAD_STAGE( 72 );
    thread_unlock(&previous);
    pw_irp_trace_thread_kill=0;''',
        "platform/ps4/pw_wine_threads.c pthread_kill",
    )
    return text
