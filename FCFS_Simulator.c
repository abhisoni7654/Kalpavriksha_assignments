#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <unistd.h>

#define HASH_SIZE 101
#define MAX_LINE 256
#define MAX_NAME 64

typedef enum {
    STATE_READY,
    STATE_RUNNING,
    STATE_WAITING,
    STATE_TERMINATED
} ProcessState;

typedef struct PCB {
    int pid;
    char name[MAX_NAME];
    int total_burst;
    int remaining_burst;
    int cpu_time_used;
    int io_start_time;
    int io_duration;
    int io_time_remaining;
    bool io_triggered;
    int completion_time;
    bool is_killed;
    ProcessState state;
    struct PCB *hash_next;
} PCB;

typedef struct QueueNode {
    PCB *pcb;
    struct QueueNode *next;
} QueueNode;

typedef struct Queue {
    QueueNode *front;
    QueueNode *rear;
    int count;
} Queue;

typedef struct KillEvent {
    int pid;
    int kill_time;
    bool executed;
    struct KillEvent *next;
} KillEvent;

PCB *pcb_map[HASH_SIZE];
Queue ready_q = {NULL, NULL, 0};
Queue waiting_q = {NULL, NULL, 0};
Queue terminated_q = {NULL, NULL, 0};
KillEvent *kill_events = NULL;
int total_processes = 0;

int hash(int pid) {
    int val = (pid < 0) ? -pid : pid;
    return val % HASH_SIZE;
}

void map_insert(PCB *process) {
    int idx = hash(process->pid);
    process->hash_next = pcb_map[idx];
    pcb_map[idx] = process;
}

PCB *map_lookup(int pid) {
    int idx = hash(pid);
    PCB *current = pcb_map[idx];
    while (current != NULL) {
        if (current->pid == pid) {
            return current;
        }
        current = current->hash_next;
    }
    return NULL;
}

void enqueue(Queue *queue, PCB *process) {
    QueueNode *node = (QueueNode *)malloc(sizeof(QueueNode));
    if (node == NULL) {
        printf("Memory allocation failed for QueueNode\n");
        exit(0);
    }
    node->pcb = process;
    node->next = NULL;
    if (queue->rear == NULL) {
        queue->front = queue->rear = node;
    } else {
        queue->rear->next = node;
        queue->rear = node;
    }
    queue->count++;
}

PCB *dequeue(Queue *queue) {
    if (queue->front == NULL) {
        return NULL;
    }
    QueueNode *temp_node = queue->front;
    PCB *process = temp_node->pcb;
    queue->front = queue->front->next;
    if (queue->front == NULL) {
        queue->rear = NULL;
    }
    free(temp_node);
    queue->count--;
    return process;
}

bool queue_remove(Queue *queue, int pid) {
    QueueNode *current = queue->front;
    QueueNode *prev = NULL;
    while (current != NULL) {
        if (current->pcb->pid == pid) {
            if (prev == NULL) {
                queue->front = current->next;
            } else {
                prev->next = current->next;
            }
            if (current == queue->rear) {
                queue->rear = prev;
            }
            free(current);
            queue->count--;
            return true;
        }
        prev = current;
        current = current->next;
    }
    return false;
}

void add_kill_event(int pid, int kill_time) {
    KillEvent *event = (KillEvent *)malloc(sizeof(KillEvent));
    if (event == NULL) {
        printf("Memory allocation failed for KillEvent\n");
        exit(0);
    }
    event->pid = pid;
    event->kill_time = kill_time;
    event->executed = false;
    event->next = kill_events;
    kill_events = event;
}

void terminate_process(PCB *process, int time, bool killed) {
    process->state = STATE_TERMINATED;
    process->completion_time = time;
    process->is_killed = killed;
    enqueue(&terminated_q, process);
}

// process kill events scheduled for the current tick
void check_kill_events(int current_tick, PCB **running_pcb) {
    KillEvent *current = kill_events;
    while (current != NULL) {
        if (!current->executed && current->kill_time == current_tick) {
            current->executed = true;
            PCB *target = map_lookup(current->pid);
            if (target != NULL && target->state != STATE_TERMINATED) {
                if (*running_pcb != NULL && (*running_pcb)->pid == target->pid) {
                    *running_pcb = NULL;
                } else if (target->state == STATE_READY) {
                    queue_remove(&ready_q, target->pid);
                } else if (target->state == STATE_WAITING) {
                    queue_remove(&waiting_q, target->pid);
                }
                terminate_process(target, current_tick, true);
            }
        }
        current = current->next;
    }
}

// update all ongoing i/o operations since they run in parallel
void update_waiting_queue() {
    QueueNode *current = waiting_q.front;
    QueueNode *prev = NULL;
    while (current != NULL) {
        PCB *process = current->pcb;
        process->io_time_remaining--;
        if (process->io_time_remaining <= 0) {
            QueueNode *to_free = current;
            if (prev == NULL) {
                waiting_q.front = current->next;
            } else {
                prev->next = current->next;
            }
            if (current == waiting_q.rear) {
                waiting_q.rear = prev;
            }
            current = current->next;
            free(to_free);
            waiting_q.count--;
            // move the process back to ready queue once i/o completes
            process->state = STATE_READY;
            enqueue(&ready_q, process);
        } else {
            prev = current;
            current = current->next;
        }
    }
}

void read_inputs() {
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), stdin) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strlen(line) == 0) {
            break;
        }
        char cmd[MAX_NAME];
        char extra;
        int arg1 = 0, arg2 = 0, arg3 = 0, arg4 = 0;
        int parsed = sscanf(line, "%63s %d %d %d %d %c", cmd, &arg1, &arg2, &arg3, &arg4, &extra);
        if (parsed == 3 && (strcmp(cmd, "KILL") == 0 || strcmp(cmd, "kill") == 0)) {
            if (arg1 <= 0 || arg2 < 0) {
                printf("Invalid KILL parameters: %s\n", line);
                continue;
            }
            add_kill_event(arg1, arg2);
        } else if (parsed == 3 || parsed == 5) {
            int pid = arg1;
            int burst = arg2;
            int io_start_time = (parsed == 5) ? arg3 : 0;
            int io_duration = (parsed == 5) ? arg4 : 0;
            if (pid <= 0 || burst <= 0 || io_start_time < 0 || io_duration < 0) {
                printf("Invalid process values: %s\n", line);
                continue;
            }
            if (io_duration > 0 && (io_start_time == 0 || io_start_time >= burst)) {
                printf("Invalid I/O start time: %s\n", line);
                continue;
            }
            if (map_lookup(pid) != NULL) {
                printf("Duplicate PID %d ignored\n", pid);
                continue;
            }
            PCB *process = (PCB *)calloc(1, sizeof(PCB));
            if (process == NULL) {
                printf("Memory allocation failed for PCB\n");
                exit(0);
            }
            strcpy(process->name, cmd);
            process->pid = pid;
            process->total_burst = burst;
            process->remaining_burst = burst;
            process->cpu_time_used = 0;
            process->io_start_time = io_start_time;
            process->io_duration = io_duration;
            process->io_time_remaining = io_duration;
            process->io_triggered = false;
            process->state = STATE_READY;
            map_insert(process);
            enqueue(&ready_q, process);
            total_processes++;
        } else {
            printf("Malformed input line: %s\n", line);
        }
    }
}

void run_simulation() {
    int current_tick = 0;
    PCB *running_pcb = NULL;
    while (terminated_q.count < total_processes) {
        // handle scheduled kills before starting the current tick
        check_kill_events(current_tick, &running_pcb);
        if (terminated_q.count >= total_processes) {
            break;
        }
        if (running_pcb == NULL && ready_q.front != NULL) {
            running_pcb = dequeue(&ready_q);
            running_pcb->state = STATE_RUNNING;
        }
        sleep(1);
        int next_tick = current_tick + 1;
        // update i/o timers for all waiting processes
        update_waiting_queue();

        if (running_pcb != NULL) {
            running_pcb->cpu_time_used++;
            running_pcb->remaining_burst--;
            if (running_pcb->remaining_burst == 0) {
                terminate_process(running_pcb, next_tick, false);
                running_pcb = NULL;
            // block the process when it reaches its scheduled i/o point
            } else if (!running_pcb->io_triggered &&
                       running_pcb->io_duration > 0 &&
                       running_pcb->cpu_time_used == running_pcb->io_start_time) {
                running_pcb->io_triggered = true;
                running_pcb->state = STATE_WAITING;
                enqueue(&waiting_q, running_pcb);
                running_pcb = NULL;
            }
        }
        current_tick = next_tick;
    }
}

void print_results() {
    printf("%-6s | %-12s | %-5s | %-5s | %-15s | %-12s | %-10s\n",
           "PID", "Name", "CPU", "I/O", "Status", "Turnaround", "Waiting");
    while (terminated_q.front != NULL) {
        PCB *process = dequeue(&terminated_q);
        if (process->is_killed) {
            printf("%-6d | %-12s | %-5d | %-5d | KILLED at %-5d | %-12s | %-10s\n", process->pid, process->name, process->total_burst, process->io_duration, process->completion_time, "", "");
        } else {
            int turnaround = process->completion_time;

            // all processes arrive at time 0, so waiting time is turnaround minus cpu burst
            int waiting = turnaround - process->total_burst;
            printf("%-6d | %-12s | %-5d | %-5d | %-15s | %-12d | %-10d\n", process->pid, process->name, process->total_burst, process->io_duration, "OK", turnaround, waiting);
        }
        free(process);
    }
}

int main() {
    for (int i = 0; i < HASH_SIZE; i++) {
        pcb_map[i] = NULL;
    }
    read_inputs();
    if (total_processes > 0) {
        run_simulation();
        print_results();
    }
    while (kill_events != NULL) {
        KillEvent *temp_node = kill_events;
        kill_events = kill_events->next;
        free(temp_node);
    }
    return 0;
}