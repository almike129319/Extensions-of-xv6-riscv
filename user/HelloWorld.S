.section .data
    hello_world:
        .asciz "Hello CS23B027! Welcome to CS3500\n"
.section .text
.global main
    main :
    li a0,1
    li a2,34
    la a1,hello_world
    # li a2,13
    li a7,16
    ecall

    li a7,2
    ecall