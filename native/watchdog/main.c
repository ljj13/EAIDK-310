int trial_feed(void);

int main(int argc, char **argv) {
    (void)argv;
    return argc == 1 ? trial_feed() : 2;
}
