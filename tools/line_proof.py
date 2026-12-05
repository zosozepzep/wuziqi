"""Independent VCF-line verification for freestyle and exact-five rules."""


def verify(case, line):
    if case["rules"] == "course2025":
        from course_proof import verify as course_verify
        return course_verify(case,line)
    if case["rules"] not in ("freestyle","exact-five"):
        raise ValueError("unsupported VCF proof rules")
    size=case["size"]
    board=[[0]*size for _ in range(size)]
    for name,side in (("black",1),("white",2)):
        for r,c in case[name]:board[r][c]=side
    attacker=1 if case["side"]=="black" else 2
    defender=3-attacker

    def legal(point):
        r,c=point
        return 0<=r<size and 0<=c<size and board[r][c]==0

    def win(point,side):
        r,c=point
        for dr,dc in ((0,1),(1,0),(1,1),(1,-1)):
            count=1
            for sign in (-1,1):
                x,y=r+sign*dr,c+sign*dc
                while 0<=x<size and 0<=y<size and board[x][y]==side:
                    count+=1;x+=sign*dr;y+=sign*dc
            if count==5 or (count>5 and case["rules"]=="freestyle"):return True
        return False

    def has_win(side):
        return any(board[r][c]==0 and win((r,c),side) for r in range(size) for c in range(size))

    if not line or len(line)%2!=1:raise ValueError("VCF must have odd positive length")
    defenses=0
    for ply in range(0,len(line),2):
        move=tuple(line[ply])
        if not legal(move):raise ValueError("illegal attack")
        board[move[0]][move[1]]=attacker
        if ply==len(line)-1:
            if not win(move,attacker):raise ValueError("final attack does not win")
            return defenses
        if win(move,attacker) or not has_win(attacker):raise ValueError("attack is not a nonterminal forcing move")
        chosen=tuple(line[ply+1])
        if not legal(chosen):raise ValueError("illegal representative defense")
        for r in range(size):
            for c in range(size):
                if board[r][c]:continue
                defenses+=1
                board[r][c]=defender
                if win((r,c),defender):raise ValueError("defender can win immediately")
                if (r,c)!=chosen and not has_win(attacker):raise ValueError("non-PV defense escapes")
                board[r][c]=0
        board[chosen[0]][chosen[1]]=defender
    raise ValueError("unterminated proof")
